// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

#include <linux/math64.h>

/* Linux networking headers */
#include <net/genetlink.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"
#include "nrc-wlan-params.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-interface.h"

/* Local module headers */
#include "nrc-mac80211.h"
#include "nrc-netlink.h"
#include "nrc-ps.h"
#include "nrc-stats.h"
#include "nrc-wlan-hal-init.h"
#include "nrc-hal-core-interface.h"
#include "nrc-apf.h"
#include "nrc-wim-wlan.h"
#include "nrc-wlan-ext-api.h"

#define NRC_NETLINK_FAMILY_NAME ("NRC-NL-FAM")
#define MAX_CAPIREQ_SIZE (32)
#define MAX_HALOW_SIZE (32)

#define NRC_FLAG_NO_NEED_PS 0x1

/*
 * Operations that exist only for debugging and certification testing are
 * compiled under CONFIG_NRC7394_DEBUG, together with the helpers they use,
 * so that a production build does not offer them on the netlink family at
 * all. Both the handler and its entry in nl_umac_nl_ops[] are guarded.
 */

static struct nrc *nrc_nw;

/* longest wait for a sleeping/waking device to run a netlink command */
#define NRC_NL_CMD_WAKE_MS 3000

/*
 * The family has parallel_ops, so the global genl_mutex is not held while a
 * command waits for the FW; this lock still runs the commands one at a time
 * (from pre_doit to post_doit), as they share the driver state.
 */
static DEFINE_MUTEX(nrc_nl_mutex);

#ifdef NRC_SUPPORT_SPLIT_OPS_NETLINK
static int nrc_nl_pre_doit(const struct genl_split_ops *ops,
			   struct sk_buff *skb, struct genl_info *info)
#else
static int nrc_nl_pre_doit(const struct genl_ops *ops, struct sk_buff *skb,
			   struct genl_info *info)
#endif
{
	struct nrc *nw = nrc_nw;
	int ret = 0;

	/* released in post_doit; pre_doit must not fail after this */
	mutex_lock(&nrc_nl_mutex);

	if (ops->internal_flags & NRC_FLAG_NO_NEED_PS) {
		return ret;
	}

	/*
	 * Wake the device and keep it awake for the netlink WIM command;
	 * post_doit allows sleep again. A failed wake does not reject the
	 * command here: a WIM to a device that does not run fails in the op.
	 */
	nrc_ps_wake_for_cmd(nw, NRC_NL_CMD_WAKE_MS,
			    NRC_PS_REASON_USER_NETLINK_CMD);

	return ret;
}

#ifdef NRC_SUPPORT_SPLIT_OPS_NETLINK
static void nrc_nl_post_doit(const struct genl_split_ops *ops,
			     struct sk_buff *skb, struct genl_info *info)
#else
static void nrc_nl_post_doit(const struct genl_ops *ops, struct sk_buff *skb,
			     struct genl_info *info)
#endif
{
	struct nrc *nw = nrc_nw;

	if (ops->internal_flags & NRC_FLAG_NO_NEED_PS)
		goto unlock;

	/*
	 * WIM command complete: sleep allowed again, resume the PS idle timer.
	 * First, so the idle-mode sleep request below is not refused.
	 */
	nrc_ps_cmd_done(nw, NRC_PS_REASON_USER_NETLINK_CMD);

	if (!nw->params->skip_idle_mode && nw->params->idle_mode &&
	    (atomic_read(&nw->scan_mode) == NRC_SCAN_MODE_IDLE ||
	     atomic_read(&nw->scan_mode) == NRC_SCAN_MODE_SCHED_SCANNING)) {
		nrc_ps_set_idle_mode(nw, "netlink post");
	}
unlock:
	mutex_unlock(&nrc_nl_mutex);
}

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static bool nrc_set_stbc_rx(struct nrc *nw, u8 stream)
{
	struct ieee80211_supported_band *sband_2g = &nw->bands[NL80211_BAND_2GHZ];
	struct ieee80211_supported_band *sband_5g = &nw->bands[NL80211_BAND_5GHZ];

	if (stream > 4)
		return false;

	if (stream == 0) {
		sband_2g->ht_cap.cap &= ~(IEEE80211_HT_CAP_RX_STBC);
		sband_5g->ht_cap.cap &= ~(IEEE80211_HT_CAP_RX_STBC);
		return true;
	}

	sband_2g->ht_cap.cap |= (stream << IEEE80211_HT_CAP_RX_STBC_SHIFT);
	sband_5g->ht_cap.cap |= (stream << IEEE80211_HT_CAP_RX_STBC_SHIFT);

	return true;
}
#endif /* CONFIG_NRC7394_DEBUG */

struct apf_filter {
	int len;
	int offset;
	uint8_t data[MAX_APF_LEN];
};

/* Longest shell command (without its NUL) whose TLV still fits the
 * WIM_MAX_SIZE skb the shell handlers allocate; the policy refuses a longer
 * one before a handler copies it in with strlen(cmd) + 1. */
#define NL_SHELL_CMD_MAX_LEN (WIM_MAX_SIZE - sizeof(struct wim_tlv) - 1)

static const struct nla_policy nl_umac_policy[NL_WFA_CAPI_ATTR_LAST] = {
	[NL_WFA_CAPI_INTF_ID] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_NAME] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_STR_VAL] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_DESTADDR] = {.type = NLA_BINARY, .len = ETH_ALEN},
	[NL_WFA_CAPI_PARAM_MCS] = {.type = NLA_U8},
	[NL_WFA_CAPI_PARAM_TID] = {.type = NLA_U8},
	[NL_WFA_CAPI_PARAM_SMPS] = {.type = NLA_U8},
	[NL_WFA_CAPI_PARAM_STBC] = {.type = NLA_U8},
	[NL_WFA_CAPI_PARAM_VENDOR1] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_VENDOR2] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_VENDOR3] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_RESPONSE] = {.type = NLA_NUL_STRING},
	[NL_WFA_CAPI_PARAM_VIF_ID] = {.type = NLA_S32},
	[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET] = {.type = NLA_S32},
	[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE] = {.type = NLA_S32},
	[NL_SHELL_RUN_CMD] = {.type = NLA_NUL_STRING,
			      .len = NL_SHELL_CMD_MAX_LEN},
	[NL_CMD_LOG_MSG] = {.type = NLA_NUL_STRING},
	[NL_CMD_LOG_TYPE] = {.type = NLA_U8},
	[NL_MGMT_FRAME_INJECTION_STYPE] = {.type = NLA_U8},
	[NL_HALOW_PARAM_NAME] = {.type = NLA_NUL_STRING},
	[NL_HALOW_PARAM_STR_VAL] = {.type = NLA_NUL_STRING},
	[NL_MIC_SCAN_CHANNEL_START] = {.type = NLA_S32},
	[NL_MIC_SCAN_CHANNEL_END] = {.type = NLA_S32},
	[NL_CMD_RECOVERY_MSG] = {.type = NLA_NUL_STRING},
	[NL_FRAME_INJECTION_BUFFER] = {.type = NLA_NUL_STRING},
	[NL_SET_IE_EID] = {.type = NLA_U16},
	[NL_SET_IE_LENGTH] = {.type = NLA_U8},
	[NL_SET_IE_DATA] = {.type = NLA_BINARY},
	[NL_SET_SAE_EID] = {.type = NLA_U16},
	[NL_SET_SAE_LENGTH] = {.type = NLA_U16},
	[NL_SET_SAE_DATA] = {.type = NLA_BINARY},
	[NL_SHELL_RUN_CMD_RAW] = {.type = NLA_NUL_STRING,
				  .len = NL_SHELL_CMD_MAX_LEN},
	[NL_AUTO_BA_ON] = {.type = NLA_U8},
	[NL_CLI_APP_DRIVER_CMD] = {.type = NLA_NUL_STRING},
	[NL_APF_PARAM_ENABLE] = {.type = NLA_BINARY, .len = sizeof(int)},
	[NL_APF_PARAM_FILTER] = {.type = NLA_BINARY,
				 .len = sizeof(struct apf_filter)},
	[NL_DCS_CHANNEL] = {.type = NLA_U16},
	[NL_DCS_VIF] = {.type = NLA_U16},
	[NL_CSA_FREQ] = {.type = NLA_U16},
	[NL_CSA_COUNT] = {.type = NLA_U16},
	[NL_RELAY_MAC] = {.type = NLA_BINARY, .len = ETH_ALEN},
};

/*
 * Joining a group needs CAP_NET_ADMIN. 6.8 checks GENL_MCAST_CAP_NET_ADMIN
 * and no longer looks at GENL_UNS_ADMIN_PERM, so test for the new flag
 * first; older kernels with per-group flags check GENL_UNS_ADMIN_PERM.
 * 5.10 has no per-group flags at all, so below 5.15 (the first LTS known
 * to carry them) nothing is asked for and the groups stay open.
 */
#if defined(GENL_MCAST_CAP_NET_ADMIN)
#define NRC_NL_MCGRP_FLAGS GENL_MCAST_CAP_NET_ADMIN
#elif KERNEL_VERSION(5, 15, 0) <= LINUX_VERSION_CODE
#define NRC_NL_MCGRP_FLAGS GENL_UNS_ADMIN_PERM
#endif

static const struct genl_multicast_group nl_umac_mcast_grps[] = {
	[NL_MCGRP_WFA_CAPI_RESPONSE] =
		{
			.name = "response",
#ifdef NRC_NL_MCGRP_FLAGS
			.flags = NRC_NL_MCGRP_FLAGS,
#endif
		},
	[NL_MCGRP_NRC_LOG] =
		{
			.name = "nrc-log",
#ifdef NRC_NL_MCGRP_FLAGS
			.flags = NRC_NL_MCGRP_FLAGS,
#endif
		},
	[NL_MCGRP_NRC_CHMGR] =
		{
			.name = "nrc-chmgr",
		},
};

static struct genl_family nrc_nl_fam = {
	.hdrsize = 0,
	.name = NRC_NETLINK_FAMILY_NAME,
	.version = 1,
	.maxattr = MAX_NL_WFA_CAPI_ATTR,
	.policy = nl_umac_policy,
	.parallel_ops = true,
	.netnsok = false,
	.pre_doit = nrc_nl_pre_doit,
	.post_doit = nrc_nl_post_doit,
	.mcgrps = nl_umac_mcast_grps,
	.n_mcgrps = ARRAY_SIZE(nl_umac_mcast_grps),
#if KERNEL_VERSION(6, 1, 0) <= LINUX_VERSION_CODE
	.resv_start_op = NL_APF_GET_PACKET_FILTER + 1,
#endif
};

void nrc_netlink_rx(struct nrc *nw, struct sk_buff *skb, u8 subtype)
{
	struct sk_buff *mcast_skb;
	void *data;

	mcast_skb = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);

	if (!mcast_skb) {
		/* The input skb is this function's to free (as on the success
		 * path below), so release it on the early returns too. */
		NRC_SKB_TRACK_FREE(nw->hdev, skb, HIF_TYPE_WIM, true, false);
		return;
	}

	data = genlmsg_put(mcast_skb, 0, 0, &nrc_nl_fam, 0, NL_CMD_LOG_EVENT);
	if (!data) {
		nlmsg_free(mcast_skb);
		NRC_SKB_TRACK_FREE(nw->hdev, skb, HIF_TYPE_WIM, true, false);
		return;
	}

	skb_put(skb, 1);
	skb->data[skb->len - 1] = 0;

	nla_put_string(mcast_skb, NL_CMD_LOG_MSG, skb->data);
	nla_put_u8(mcast_skb, NL_CMD_LOG_TYPE, subtype);
	genlmsg_end(mcast_skb, data);

	genlmsg_multicast(&nrc_nl_fam, mcast_skb, 0, NL_MCGRP_NRC_LOG,
			  GFP_KERNEL);

	/* Track RX SKB free (LOG type from backend) */
	NRC_SKB_TRACK_FREE(nw->hdev, skb, HIF_TYPE_WIM, true, false);
}

static void _nrc_netlink_chmgr_send(struct sk_buff *mcast_skb, void *data)
{
	int ret;

	genlmsg_end(mcast_skb, data);
	ret = genlmsg_multicast(&nrc_nl_fam, mcast_skb, 0, NL_MCGRP_NRC_CHMGR,
				GFP_KERNEL);
	/* -ESRCH: no chmgrd subscribed; the FW re-arms after its timeout */
	if (ret)
		DBG_HIF("chmgr event not delivered (%d)", ret);
}

static void *_nrc_netlink_chmgr_new(u8 cmd, struct sk_buff **mcast_skb)
{
	void *data;

	*mcast_skb = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!*mcast_skb)
		return NULL;

	data = genlmsg_put(*mcast_skb, 0, 0, &nrc_nl_fam, 0, cmd);
	if (!data)
		nlmsg_free(*mcast_skb);
	return data;
}

/* DCS switch request from the FW: target proxy channel and vif */
void nrc_netlink_dcs_switch_req(struct nrc *nw, u16 channel, u16 vif)
{
	struct sk_buff *mcast_skb;
	void *data = _nrc_netlink_chmgr_new(NL_CMD_DCS_SWITCH, &mcast_skb);

	if (!data)
		return;
	if (nla_put_u16(mcast_skb, NL_DCS_CHANNEL, channel) ||
	    nla_put_u16(mcast_skb, NL_DCS_VIF, vif)) {
		nlmsg_free(mcast_skb);
		return;
	}
	_nrc_netlink_chmgr_send(mcast_skb, data);
}

/* A relay joined below this AP: the FW stopped its channel manager */
void nrc_netlink_chmgr_relay(struct nrc *nw, const u8 *mac)
{
	struct sk_buff *mcast_skb;
	void *data = _nrc_netlink_chmgr_new(NL_CMD_CHMGR_RELAY, &mcast_skb);

	if (!data)
		return;
	if (nla_put(mcast_skb, NL_RELAY_MAC, ETH_ALEN, mac)) {
		nlmsg_free(mcast_skb);
		return;
	}
	_nrc_netlink_chmgr_send(mcast_skb, data);
}

void nrc_netlink_trigger_recovery(struct nrc *nw)
{
	struct sk_buff *mcast_skb;
	void *data;

	mcast_skb = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);

	if (!mcast_skb)
		return;

	data = genlmsg_put(mcast_skb, 0, 0, &nrc_nl_fam, 0, NL_CMD_RECOVERY);
	if (!data) {
		nlmsg_free(mcast_skb);
		return;
	}
	nla_put_string(mcast_skb, NL_CMD_RECOVERY_MSG, "recovery");
	genlmsg_end(mcast_skb, data);

	genlmsg_multicast(&nrc_nl_fam, mcast_skb, 0, NL_MCGRP_NRC_LOG,
			  GFP_KERNEL);
}

static int capi_sta_reply(int id, struct genl_info *info, const char *response)
{
	struct sk_buff *msg;
	void *hdr;

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, id);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}
	nla_put_string(msg, NL_WFA_CAPI_PARAM_RESPONSE, response);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_sta_reply_ok(int id, struct genl_info *info)
{
	return capi_sta_reply(id, info, NL_WFA_CAPI_RESP_OK);
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_sta_reply_fail(int id, struct genl_info *info)
{
	return capi_sta_reply(id, info, NL_WFA_CAPI_RESP_ERR);
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int halow_reply(int id, struct genl_info *info, const char *response)
{
	struct sk_buff *msg;
	void *hdr;

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, id);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	nla_put_string(msg, NL_HALOW_RESPONSE, response);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}
#endif /* CONFIG_NRC7394_DEBUG */

/* capi_sta_get_info - return vendor specific information
 *
 * Wi-Fi Test Suite Control API Spec 7.17
 *
 * Return: vendor specfic information (can be multiple)
 */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_sta_get_info(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *msg;
	void *hdr;
	int rc = 0;

	DBG_CAPI("%s()", __func__);

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam, 0,
			  NL_WFA_CAPI_STA_GET_INFO);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	nla_put_string(msg, NL_WFA_CAPI_PARAM_VENDOR1, "vendor_test1");
	nla_put_string(msg, NL_WFA_CAPI_PARAM_VENDOR2, "vendor_test2");
	nla_put_string(msg, NL_WFA_CAPI_PARAM_VENDOR3, "vendor_test3");

	genlmsg_end(msg, hdr);

	rc = genlmsg_reply(msg, info);

	return rc;
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int halow_set_dut(struct sk_buff *skb, struct genl_info *info)
{
	uint8_t param_name[MAX_HALOW_SIZE] = {
		0,
	};
	uint8_t str_value[MAX_HALOW_SIZE] = {
		0,
	};

	/* All attributes are required; reject the request if any is missing */
	if (!info->attrs[NL_HALOW_PARAM_NAME] ||
	    !info->attrs[NL_HALOW_PARAM_STR_VAL]) {
		ERR("missing required attribute");
		return -EINVAL;
	}

	/*
	 * Bound the copy by the destination buffer size, not the
	 * caller-supplied source length, to avoid a stack overflow.
	 */
#if KERNEL_VERSION(5, 11, 0) <= LINUX_VERSION_CODE
	nla_strscpy(param_name, info->attrs[NL_HALOW_PARAM_NAME],
		    sizeof(param_name));

	nla_strscpy(str_value, info->attrs[NL_HALOW_PARAM_STR_VAL],
		    sizeof(str_value));
#else
	nla_strlcpy(param_name, info->attrs[NL_HALOW_PARAM_NAME],
		    sizeof(param_name));

	nla_strlcpy(str_value, info->attrs[NL_HALOW_PARAM_STR_VAL],
		    sizeof(str_value));
#endif

	DBG_CAPI("%s(name:\"%s\",val:\"%s\")", __func__, param_name, str_value);

	if (!strcasecmp(param_name, "AMPDU")) {
		/* Enable or disable the AMPDU Aggregation feature
		 * param = ["Enable"|"Disable"]
		 */
		if (!strcasecmp(str_value, "Enable")) {
			nrc_nw->hdev->ampdu_supported = true;
			nrc_nw->ampdu_reject = false;
			nrc_nw->amsdu_supported = true;
		} else if (!strcasecmp(str_value, "Disable")) {
			nrc_nw->hdev->ampdu_supported = false;
			nrc_nw->ampdu_reject = true;
			nrc_nw->amsdu_supported = false;
		} else {
			DBG_CAPI("%s Unsupported value (%s)", __func__,
				 str_value);
			goto halow_not_supported;
		}
		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(
			skb, WIM_TLV_AMSDU_SUPPORT,
			sizeof(nrc_nw->hdev->ampdu_supported),
			&nrc_nw->hdev->ampdu_supported);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);
	} else if (!strcasecmp(param_name, "AMSDU")) {
		/* Enable or disable the AMSDU Aggregation feature
		 * param = ["Enable"|"Disable"]
		 */
		if (!strcasecmp(str_value, "enable"))
			nrc_nw->amsdu_supported = false;
		else if (!strcasecmp(str_value, "disable"))
			nrc_nw->amsdu_supported = true;
		else {
			DBG_CAPI("%s Unsupported value (%s)", __func__,
				 str_value);
			goto halow_not_supported;
		}
		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_AMSDU_SUPPORT,
					    sizeof(nrc_nw->amsdu_supported),
					    &nrc_nw->amsdu_supported);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);
	} else if (!strcasecmp(param_name, "Enable_SGI")) {
		/* param = ["1M"|"2M"|"4M"|"8M"|"16M"|"All"] */
		u32 sgi = BIT(WIM_BW_1M) | BIT(WIM_BW_2M) | BIT(WIM_BW_4M);

		if (strcasecmp(str_value, "All") != 0)
			goto halow_not_supported;

		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_SGI, sizeof(sgi),
					    &sgi);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);
	} else if (!strcasecmp(param_name, "1mhz_ctrl_resp")) {
		u32 val = 0;

		if (!strcasecmp(str_value, "Enable"))
			val = 1;
		else if (!strcasecmp(str_value, "Disable"))
			val = 0;
		else
			goto halow_not_supported;

		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_1MHZ_CTRL_RSP,
					    sizeof(val), &val);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);

	} else if (!strcasecmp(param_name, "Color_Indication")) {
		long lcolor = 0;
		u32 color = 0;

		if (kstrtol(str_value, 10, &lcolor) < 0)
			goto halow_not_supported;
		color = lcolor;
		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_COLOR_IND,
					    sizeof(color), &color);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);

	} else if (!strcasecmp(param_name, "Tim_Mode")) {
		u32 val = 0;

		if (!strcasecmp(str_value, "OLB"))
			val = WIM_TIM_OLB;
		else if (!strcasecmp(str_value, "Single_AID"))
			val = WIM_TIM_SINGLE_AID;
		else if (!strcasecmp(str_value, "BlockBitmap"))
			val = WIM_TIM_BLOCK_BMP;
		else
			goto halow_not_supported;

		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_S1G_TIM_MODE,
					    sizeof(val), &val);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);

	} else if (!strcasecmp(param_name, "Disable_SGI")) {
		u32 sgi = 0;

		if (strcasecmp(str_value, "All") != 0)
			goto halow_not_supported;

		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_SGI, sizeof(sgi),
					    &sgi);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);
	} else if (!strcasecmp(param_name, "Block_Frame")) {
		if (!strcasecmp(str_value, "Enable"))
			nrc_nw->block_frame = true;
		else if (!strcasecmp(str_value, "Disable"))
			nrc_nw->block_frame = false;
		else
			goto halow_not_supported;
	} else if (!strcasecmp(param_name, "Keep_Alive")) {
		if (!strcasecmp(str_value, "data")) {
			if (nrc_wlan_send_null_data(nrc_nw))
				goto halow_not_supported;
		} else
			goto halow_not_supported;

	} else if (!strcasecmp(param_name, "STA_Type")) {
		/* SGI20 Enable or disable the Short Guard Interval feature
		 * param = ["Sensor"|"Non-sensor"|"Both"]
		 */
		u32 sta = 0;
		bool pv1_enable = false;

		if (!strcasecmp(str_value, "Sensor")) {
			sta = WIM_S1G_STA_TYPE_SENSOR;
			pv1_enable = true;
		} else if (!strcasecmp(str_value, "Non_Sensor")) {
			sta = WIM_S1G_STA_TYPE_NON_SENSOR;
		} else if (!strcasecmp(str_value, "Both")) {
			sta = WIM_S1G_STA_TYPE_BOTH;
			pv1_enable = true;
		} else
			goto halow_not_supported;

		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto halow_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_S1G_STA_TYPE,
					    sizeof(sta), &sta);
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_S1G_PV1,
					    sizeof(pv1_enable), &pv1_enable);
		nrc_hal_ops_wim_send(skb, GFP_KERNEL);
	} else if (!strcasecmp(param_name, "Operating_Channel")) {
		goto halow_not_supported;
	} else if (!strcasecmp(param_name, "Primary_Channel")) {
		goto halow_not_supported;
	} else if (!strcasecmp(param_name, "Bandwidth")) {
		goto halow_not_supported;
	} else if (!strcasecmp(param_name, "1Mhz_Duplicated_PPDU")) {
		goto halow_not_supported;
	} else if (!strcasecmp(param_name, "ACK_Policy")) {
		goto halow_not_supported;
	} else
		goto halow_not_supported;

	return halow_reply(NL_HALOW_SET_DUT, info, NL_HALOW_RESP_OK);

halow_not_supported:
	return halow_reply(NL_HALOW_SET_DUT, info, NL_HALOW_RESP_NOT_SUPP);
}
#endif /* CONFIG_NRC7394_DEBUG */

/* capi_sta_set_11n - set 11n STA settings
 *
 * This function must not be called during RIFS testing.
 *
 * According to the spec, CA should send "ERROR" response back
 * when the request command is not supported,
 * otherwise CA does not need to response
 *
 * Wi-Fi Test Suite Control API Spec 7.47
 *
 * Return: "COMPLETE" or "ERROR"
 *
 */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_sta_set_11n(struct sk_buff *skb, struct genl_info *info)
{
	uint8_t param_name[MAX_CAPIREQ_SIZE] = {
		0,
	};
	uint8_t str_value[MAX_CAPIREQ_SIZE] = {
		0,
	};
	uint16_t u8_value = 0;

	/* All attributes are required; reject the request if any is missing */
	if (!info->attrs[NL_WFA_CAPI_PARAM_NAME] ||
	    !info->attrs[NL_WFA_CAPI_PARAM_STR_VAL]) {
		ERR("missing required attribute");
		return -EINVAL;
	}

	/*
	 * Bound the copy by the destination buffer size, not the
	 * caller-supplied source length, to avoid a stack overflow.
	 */
#if KERNEL_VERSION(5, 11, 0) <= LINUX_VERSION_CODE
	nla_strscpy(param_name, info->attrs[NL_WFA_CAPI_PARAM_NAME],
		    sizeof(param_name));

	nla_strscpy(str_value, info->attrs[NL_WFA_CAPI_PARAM_STR_VAL],
		    sizeof(str_value));
#else
	nla_strlcpy(param_name, info->attrs[NL_WFA_CAPI_PARAM_NAME],
		    sizeof(param_name));

	nla_strlcpy(str_value, info->attrs[NL_WFA_CAPI_PARAM_STR_VAL],
		    sizeof(str_value));
#endif

	DBG_CAPI("%s(name:\"%s\",val:\"%s\")", __func__, param_name, str_value);

	if (!strcasecmp(param_name, "40_Intolerant")) {
		/* Enable or disable the 40 MHz Intolerant feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
		goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "ADDBA_Reject")) {
		/* Enable or disable the rejecting any ADDBA request by sending
		 * ADDBA response with the status decline
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);

		if (!strcasecmp(str_value, "enable")) {
			nrc_nw->hdev->ampdu_supported = false;

		} else if (!strcasecmp(str_value, "disable")) {
			nrc_nw->hdev->ampdu_supported = true;
		} else {
			DBG_CAPI("%s Unsupported value (%s)", __func__,
				 str_value);
		}

	} else if (!strcasecmp(param_name, "AMPDU")) {
		/* Enable or disable the AMPDU Aggregation feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
		if (!strcasecmp(str_value, "enable")) {
			nrc_nw->hdev->ampdu_supported = false;

		} else if (!strcasecmp(str_value, "disable")) {
			nrc_nw->hdev->ampdu_supported = true;
		} else {
			DBG_CAPI("%s Unsupported value (%s)", __func__,
				 str_value);
		}

	} else if (!strcasecmp(param_name, "AMSDU")) {
		/* Enable or disable the AMSDU Aggregation feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);

		if (!strcasecmp(str_value, "enable")) {
			nrc_nw->amsdu_supported = false;

		} else if (!strcasecmp(str_value, "disable")) {
			nrc_nw->amsdu_supported = true;
		} else {
			DBG_CAPI("%s Unsupported value (%s)", __func__,
				 str_value);
		}

	} else if (!strcasecmp(param_name, "Greenfield")) {
		/* Enable or disable the HT Greenfield feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
		goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "MCS_FixedRate")) {
		/* Fixed MCS rate
		 * param = [0...31]
		 */
		long lmcs = 0;
		u32 mcs = 0;
		int ret;

		if (kstrtol(str_value, 10, &lmcs) < 0)
			goto wfa_not_supported;
		if (lmcs < 0 || lmcs > 32)
			goto wfa_not_supported;
		mcs = lmcs;
		if (!nrc_nw)
			goto wfa_not_supported;
		skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SET, WIM_MAX_SIZE);
		if (!skb)
			goto wfa_not_supported;
		nrc_hal_ops_wim_skb_add_tlv(skb, WIM_TLV_MCS, sizeof(mcs),
					    &mcs);
		ret = nrc_hal_ops_wim_send(skb, GFP_KERNEL);

		if (ret < 0) {
			DBG_CAPI("%s: Failed to send WIM_CMD (MCS) ", __func__);
			goto wfa_not_supported;
		}

	} else if (!strcasecmp(param_name, "MCS32")) {
		/* Enable or disable HT Duplicate Mode
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
		goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "Reset_Default")) {
		/* Reset the station to program's default configuration
		 * param = "11n"
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
	} else if (!strcasecmp(param_name, "RIFS")) {
		/* Enable/disable the RIFS feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
	} else if (!strcasecmp(param_name, "RXSP_Stream")) {
		/* Rx spatial streams
		 * param = ["1SS"|"2SS"|"3SS"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);

	} else if (!strcasecmp(param_name, "SGI20")) {
		/* SGI20 Enable or disable the Short Guard Interval feature
		 * param = ["Enable"|"Disable"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
	} else if (!strcasecmp(param_name, "SMPS")) {
		/* SM Power Save Mode
		 * param = [0...2]
		 */
		DBG_CAPI("%s(%s, %d)", __func__, param_name, u8_value);
		goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "STBC_RX")) {
		/* STBC receive streams
		 * param = [0...4]
		 */
		long lstbc;

		if (kstrtol(str_value, 10, &lstbc) < 0)
			goto wfa_not_supported;

		if (lstbc < 0 || lstbc > 4)
			goto wfa_not_supported;

		if (!nrc_set_stbc_rx(nrc_nw, (u8)lstbc))
			goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "STBC_TX")) {
		/* STBC transmit streams
		 * param = [0...4]
		 */
		u8 stbc;

		if (!info->attrs[NL_WFA_CAPI_PARAM_STBC])
			return -EINVAL;
		stbc = nla_get_u8(info->attrs[NL_WFA_CAPI_PARAM_STBC]);

		DBG_CAPI("%s(%s, %d)", __func__, param_name, stbc);
		goto wfa_not_supported;
	} else if (!strcasecmp(param_name, "TXSP_Stream")) {
		/* Tx spatial stream
		 * param = ["1SS"|"2SS"|"3SS"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
	} else if (!strcasecmp(param_name, "Width")) {
		/* 802.11n channel width
		 * param = ["20"|"40"|"Auto"]
		 */
		DBG_CAPI("%s(%s, %s)", __func__, param_name, str_value);
	} else {
		return capi_sta_reply_fail(NL_WFA_CAPI_STA_SET_11N, info);
	}
	return capi_sta_reply_ok(NL_WFA_CAPI_STA_SET_11N, info);

wfa_not_supported:
	return capi_sta_reply_fail(NL_WFA_CAPI_STA_SET_11N, info);
}
#endif /* CONFIG_NRC7394_DEBUG */

/* A CAPI block ack / MMIC request: the TID and the peer (NULL: the AP) */
struct capi_data {
	u8 tid;
	u8 *addr;
};

/* capi_sta_send_addba - Send ADDBA Request to associated AP
 *
 * Wi-Fi Test Suite Control API Spec 7.47
 *
 * @Interface : Interface ID
 * @TID : Traffic ID
 * Return: "None"
 */
static int capi_sta_send_addba(struct sk_buff *skb, struct genl_info *info)
{
	struct capi_data param = {0};
	struct nrc_hif_device *hdev;
	bool done;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}

	nrc_nw->hdev->ampdu_supported = true;

	if (!info->attrs[NL_WFA_CAPI_PARAM_TID])
		return capi_sta_reply(NL_WFA_CAPI_SEND_ADDBA, info,
				      NL_WFA_CAPI_RESP_ERR);

	param.tid = nla_get_u8(info->attrs[NL_WFA_CAPI_PARAM_TID]);
	if (info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) {
		if (nla_len(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) <
		    ETH_ALEN) {
			ERR("destination address attribute too short");
			return -EINVAL;
		}
		param.addr = nla_data(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]);
	}

	DBG_CAPI("%s(%d,%pM)", __func__, param.tid, param.addr);

	done = nrc_wlan_tx_ba_session(nrc_nw, param.addr, param.tid, true);
	if (!done)
		ERR("WFA_CAPI: failed to send ADDBA");

	return capi_sta_reply(NL_WFA_CAPI_SEND_ADDBA, info,
			      done ? NL_WFA_CAPI_RESP_OK : NL_WFA_CAPI_RESP_ERR);
}

/* capi_sta_send_delba - Send DELBA Request to associated AP
 */
static int capi_sta_send_delba(struct sk_buff *skb, struct genl_info *info)
{
	struct capi_data param = {0};
	struct nrc_hif_device *hdev;
	bool done;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}

	nrc_nw->hdev->ampdu_supported = true;

	if (!info->attrs[NL_WFA_CAPI_PARAM_TID])
		return capi_sta_reply(NL_WFA_CAPI_SEND_DELBA, info,
				      NL_WFA_CAPI_RESP_ERR);

	param.tid = nla_get_u8(info->attrs[NL_WFA_CAPI_PARAM_TID]);
	if (info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) {
		if (nla_len(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) <
		    ETH_ALEN) {
			ERR("destination address attribute too short");
			return -EINVAL;
		}
		param.addr = nla_data(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]);
	}

	DBG_CAPI("%s(%d,%pM)", __func__, param.tid, param.addr);

	done = nrc_wlan_tx_ba_session(nrc_nw, param.addr, param.tid, false);
	if (!done)
		ERR("WFA_CAPI: failed to send DELBA");

	return capi_sta_reply(NL_WFA_CAPI_SEND_DELBA, info,
			      done ? NL_WFA_CAPI_RESP_OK : NL_WFA_CAPI_RESP_ERR);
}

/**************************************************************************/ /**
 * FunctionName	: capi_bss_max_idle_offset
 * Description	: Set the offset of max bss idle timer through netlink.
 *				  Use below parameter passed via Netlink
 *				  NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET: S32
 * Parameters	: skb(struct sk_buff*)
 *				: info(struct genl_info*)
 * Returns		: int(capi_sta_reply)
 */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_bss_max_idle_offset(struct sk_buff *skb, struct genl_info *info)
{
	int32_t bss_max_idle_offset;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}

	if (!info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET])
		return capi_sta_reply(NL_WFA_CAPI_BSS_MAX_IDLE_OFFSET, info,
				      NL_WFA_CAPI_RESP_ERR);

	bss_max_idle_offset =
		nla_get_s32(info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET]);
	nrc_nw->params->bss_max_idle_offset = bss_max_idle_offset;

	DBG_CAPI("%s(%d)", __func__, bss_max_idle_offset);

	return capi_sta_reply(NL_WFA_CAPI_BSS_MAX_IDLE_OFFSET, info,
			      NL_WFA_CAPI_RESP_NONE);
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int s1g_unscaled_interval_max = 0x3fff;

static int convert_usf(int interval)
{
	int ui, usf = 0, interval_usf;

	if (interval <= s1g_unscaled_interval_max) {
		ui = interval;
		usf = 0;
	} else if (interval / 10 <= s1g_unscaled_interval_max) {
		ui = interval / 10;
		usf = 1;
	} else if (interval / 1000 <= s1g_unscaled_interval_max) {
		ui = interval / 1000;
		usf = 2;
	} else if (interval / 10000 <= s1g_unscaled_interval_max) {
		ui = interval / 10000;
		usf = 3;
	} else {
		ui = 0;
		usf = 0;
	}

	interval_usf = (usf << 14) + ui;

	return interval_usf;
}
#endif /* CONFIG_NRC7394_DEBUG */

/*
 * FunctionName	: capi_bss_max_idle
 * Description	: Set the max bss idle through netlink.
 *					Use below parameter passed via Netlink
 *					NL_WFA_CAPI_PARAM_BSS_MAX_IDLE: S32
 *					NL_WFA_CAPI_PARAM_VIF_ID: S32
 *					NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET: S32 //AUTO_USF Setting
 * Parameters	: skb(struct sk_buff*)
 *				: info(struct genl_info*)
 * Returns		: int(capi_sta_reply)
 */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int capi_bss_max_idle(struct sk_buff *skb, struct genl_info *info)
{
	int32_t max_idle, vif_id, no_usf_auto_convert;
	struct ieee80211_vif *vif;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}

	if ((!info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE]) ||
	    (!info->attrs[NL_WFA_CAPI_PARAM_VIF_ID])) {
		return capi_sta_reply(NL_WFA_CAPI_BSS_MAX_IDLE, info,
				      NL_WFA_CAPI_RESP_ERR);
	}

	max_idle = nla_get_s32(info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE]);
	vif_id = nla_get_s32(info->attrs[NL_WFA_CAPI_PARAM_VIF_ID]);
	if (vif_id < 0 || vif_id >= NR_NRC_VIF)
		return capi_sta_reply(NL_WFA_CAPI_BSS_MAX_IDLE, info,
				      NL_WFA_CAPI_RESP_ERR);
	no_usf_auto_convert = 0;
	if (info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET])
		no_usf_auto_convert = nla_get_s32(
			info->attrs[NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET]);

	vif = nrc_nw->vif[vif_id];

	DBG_CAPI("%s (no_usf_auto_convert:%d) (max_idle:%d)", __func__,
		 no_usf_auto_convert, max_idle);

	if (vif) {
		struct nrc_vif *i_vif;
		i_vif = to_i_vif(vif);
		if (nrc_mac_is_s1g(nrc_nw->hdev) && max_idle) {
			/* bss_max_idle: in unit of 1000 TUs (1024ms = 1.024 seconds) */
			if (max_idle > S1G_UNSCALED_INTERVAL_MAX * 10000 ||
			    max_idle <= 0) {
				i_vif->max_idle_period = 0;
			} else {
				/* (Default) Convert in USF Format (Value (14bit) * USF(2bit)) and save it */
				if (no_usf_auto_convert) {
					i_vif->max_idle_period = max_idle;
					nrc_mac_set_no_convert_usf(true);
				} else {
					i_vif->max_idle_period =
						convert_usf(max_idle);
					nrc_mac_set_no_convert_usf(false);
				}
			}
		} else {
			if (max_idle > __UINT16_MAX__ || max_idle <= 0) {
				i_vif->max_idle_period = 0;
			} else {
				i_vif->max_idle_period = max_idle;
			}
		}
		DBG_CAPI(
			"%s (no_convert:%d) max_idle(%d) vs converted_max_idle(%d)",
			__func__, no_usf_auto_convert, max_idle,
			i_vif->max_idle_period);
	}

	return capi_sta_reply(NL_WFA_CAPI_BSS_MAX_IDLE, info,
			      vif != NULL ? NL_WFA_CAPI_RESP_NONE :
					    NL_WFA_CAPI_RESP_ERR);
}
#endif /* CONFIG_NRC7394_DEBUG */

/* test_mmic_failure - Trigger MMIC failture event to cfg80211
 *
 * @ TID : Traffic ID, "0" will be used if TID is omitted.
 * @ SA	: Source Address,  BSSID will be used if SA is omitted.
 * Return: "Ok" if success, "Fail" if failed
 */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int test_mmic_failure(struct sk_buff *skb, struct genl_info *info)
{
	struct capi_data param = {0};
	bool done;

	if (info->attrs[NL_WFA_CAPI_PARAM_TID])
		param.tid = nla_get_u8(info->attrs[NL_WFA_CAPI_PARAM_TID]);

	if (info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) {
		if (nla_len(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]) <
		    ETH_ALEN) {
			ERR("destination address attribute too short");
			return -EINVAL;
		}
		param.addr = nla_data(info->attrs[NL_WFA_CAPI_PARAM_DESTADDR]);
	}

	DBG_CAPI("%s(%d,%pM)", __func__, param.tid, param.addr);

	done = nrc_wlan_inject_mmic_failure(nrc_nw, param.addr);
	if (!done)
		ERR("WFA_CAPI: failed to generate MMIC failure");

	return capi_sta_reply(NL_TEST_MMIC_FAILURE, info,
			      done ? NL_WFA_CAPI_RESP_NONE : NL_WFA_CAPI_RESP_ERR);
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int nrc_inject_mgmt_frame(struct sk_buff *skb, struct genl_info *info)
{
	struct nrc_hif_device *hdev = nrc_nw->hdev;
	struct sk_buff *skb_mgmt = NULL;
	struct ieee80211_hdr_3addr *hdr = NULL;
	const int tailroom = 100;
	u8 injector[ETH_ALEN] = {0x2, 0x0, 0x1, 0x1, 0x1, 0x1};
	/*u8 *pos;*/
	u8 stype = 0;

	if (info->attrs[NL_MGMT_FRAME_INJECTION_STYPE])
		stype = nla_get_u8(info->attrs[NL_MGMT_FRAME_INJECTION_STYPE]);
	else
		goto fail_over;

	skb_mgmt = dev_alloc_skb(nrc_nw->hw->extra_tx_headroom + sizeof(*hdr) +
				 +tailroom);
	if (!skb_mgmt)
		goto fail_over;

	/* Track FRAME SKB allocation (TX path - mgmt injection) */
	NRC_SKB_TRACK_ALLOC(nrc_nw->hdev, skb_mgmt, HIF_TYPE_FRAME, false,
			    false);

	skb_reserve(skb_mgmt, nrc_nw->hw->extra_tx_headroom);

	/* Zeroed: a stale seq_ctrl fragment number would make mac80211 drop it */
	hdr = skb_put_zero(skb_mgmt, sizeof(*hdr));
	hdr->frame_control = cpu_to_le16(IEEE80211_FTYPE_MGMT | (stype << 4));
	/* TO DO - consider multiple vifs */
	ether_addr_copy(hdr->addr1, hdev->mac_addr[0].addr);
	ether_addr_copy(hdr->addr2, injector);
	/* TO DO - consider multiple vifs */
	ether_addr_copy(hdr->addr3, hdev->mac_addr[0].addr);

	switch (stype << 4) {
	case IEEE80211_STYPE_AUTH:
		/* Authentication Algorithm */
		put_unaligned_le16(0, skb_put(skb_mgmt, 2));
		/* Authentication SEQ */
		put_unaligned_le16(1, skb_put(skb_mgmt, 2));
		/* Status code */
		put_unaligned_le16(0, skb_put(skb_mgmt, 2));
		break;
	case IEEE80211_STYPE_ASSOC_REQ:
		/* Capabilities Information */
		put_unaligned_le16(0x0421, skb_put(skb_mgmt, 2));
		/* Listen Interval */
		put_unaligned_le16(10, skb_put(skb_mgmt, 2));
		break;
	default:
		goto fail_over;
	}
	nrc_mac_rx_deliver(nrc_nw, skb_mgmt);
	return 0;

fail_over:
	if (skb_mgmt) {
		/* Track error path SKB free */
		NRC_SKB_TRACK_FREE(nrc_nw->hdev, skb_mgmt, HIF_TYPE_FRAME,
				   false, false);
	}

	return -EIO;
}
#endif /* CONFIG_NRC7394_DEBUG */

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int nrc_shell_run_simple(struct sk_buff *skb, struct genl_info *info)
{
	char *cmd = NULL;
	struct sk_buff *wim_skb;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}
	if (!nrc_access_vif(nrc_nw)) {
		ERR("Can't send command");
		return -EIO;
	}

	if (info->attrs[NL_SHELL_RUN_CMD])
		cmd = nla_data(info->attrs[NL_SHELL_RUN_CMD]);

	if (!cmd)
		return -EINVAL;

	if (tlv_len(nla_len(info->attrs[NL_SHELL_RUN_CMD])) > WIM_MAX_SIZE)
		return -EMSGSIZE;

	wim_skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SHELL, WIM_MAX_SIZE);

	if (!wim_skb)
		return -EINVAL;

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_SHELL_CMD, strlen(cmd) + 1,
				    cmd);
	nrc_hal_ops_wim_send(wim_skb, GFP_KERNEL);

	return 0;
}
#endif /* CONFIG_NRC7394_DEBUG */

enum nrc_shell_run_state { NRC_SHELL_IDLE, NRC_SHELL_RUNNING };

static atomic_t nrc_shell_running_state = ATOMIC_INIT(NRC_SHELL_IDLE);

/*
 * Try to transition from IDLE to RUNNING atomically.
 * Returns true if the caller acquired the "running" slot, false if already busy.
 */
static bool nrc_shell_try_acquire(void)
{
	return atomic_cmpxchg(&nrc_shell_running_state, NRC_SHELL_IDLE,
			      NRC_SHELL_RUNNING) == NRC_SHELL_IDLE;
}

static void nrc_shell_release(void)
{
	WARN_ON_ONCE(atomic_read(&nrc_shell_running_state) !=
		     NRC_SHELL_RUNNING);
	atomic_set(&nrc_shell_running_state, NRC_SHELL_IDLE);
}

/*
 * nrc_wim_resp_tlv_copy - copy the first TLV value of a WIM response
 * @resp: the response SKB (data starts at struct wim)
 * @dst: destination buffer
 * @dst_len: bytes available in @dst
 *
 * Copies the whole value only when it fits: a TLV header that is missing, a
 * length that claims more than arrived, or a value longer than @dst_len is
 * rejected with -EMSGSIZE, counted and logged (rate-limited), and nothing
 * is copied. Returns the number of bytes copied (0 for an empty value).
 */
static ssize_t nrc_wim_resp_tlv_copy(const struct sk_buff *resp, void *dst,
				     size_t dst_len)
{
	const struct wim_tlv *tlv;
	size_t payload_len;

	/* The TLV header must be inside the response before tlv->l is read */
	if (resp->len < sizeof(struct wim) + sizeof(struct wim_tlv))
		goto reject;
	tlv = (const struct wim_tlv *)(resp->data + sizeof(struct wim));
	payload_len = resp->len - sizeof(struct wim) - sizeof(struct wim_tlv);

	/* A value that did not fully arrive or does not fit is not truncated */
	if (tlv->l > payload_len || tlv->l > dst_len)
		goto reject;
	memcpy(dst, tlv->v, tlv->l);
	return tlv->l;

reject:
	/* Count and report the rejection; the caller treats it as a failure */
	atomic_inc(&nrc_wlan_wim_tlv_drop);
	if (net_ratelimit())
		pr_warn("nrc: WIM response TLV rejected (len %u, cap %zu)\n",
			resp->len, dst_len);
	return -EMSGSIZE;
}

static int nrc_shell_run(struct sk_buff *skb, struct genl_info *info)
{
	char *cmd = NULL;
	char cmd_resp[512] = {};
	struct sk_buff *msg, *wim_skb, *wim_resp;
	void *hdr;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}
	if (!nrc_access_vif(nrc_nw)) {
		ERR("Can't send command");
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_SHELL_RUN_CMD);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_SHELL_RUN_CMD])
		cmd = nla_data(info->attrs[NL_SHELL_RUN_CMD]);

	if (!nrc_shell_try_acquire()) {
		ERR("nrc_shell_run: busy, rejecting concurrent request");
		strcpy(cmd_resp, "Failed");
		nla_put_string(msg, NL_SHELL_RUN_CMD_RESP, cmd_resp);
		genlmsg_end(msg, hdr);
		return genlmsg_reply(msg, info);
	}

	if (!cmd) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EINVAL;
	}

	if (tlv_len(nla_len(info->attrs[NL_SHELL_RUN_CMD])) > WIM_MAX_SIZE) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EMSGSIZE;
	}

	wim_skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SHELL, WIM_MAX_SIZE);

	if (!wim_skb) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EINVAL;
	}

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_SHELL_CMD, strlen(cmd) + 1,
				    cmd);

	if (!strncmp(cmd, "test", strlen("test"))) {
		DBG_STATE("Enable skip_idle_mode for test");
		hdev->params->skip_idle_mode = 1;
	} else if (hdev->params->skip_idle_mode) {
		DBG_STATE("Disable skip_idle_mode");
		hdev->params->skip_idle_mode = 0;
	}

	if (nrc_hal_ops_wim_send_sync(wim_skb, (WIM_RESP_TIMEOUT * 300), false,
				      &wim_resp))
		wim_resp = NULL;

	if (wim_resp) {
		struct wim *wim = (struct wim *)wim_resp->data;

		if (wim->cmd == WIM_CMD_SHELL) {
			ssize_t copy_len = nrc_wim_resp_tlv_copy(
				wim_resp, cmd_resp, sizeof(cmd_resp) - 1);

			/* A rejected response is reported as a failure */
			if (copy_len < 0)
				strcpy(cmd_resp, "Failed");
			else
				cmd_resp[copy_len] = 0;
			DBG_CAPI("%s[%s]", __func__, cmd_resp);
		}
		/* Track WIM response SKB free with parsed cmd/event */
		NRC_SKB_TRACK_WIM_FREE(hdev, wim_resp, wim->cmd, wim->event,
				       true, false);
	} else {
		strcpy(cmd_resp, "Failed");
	}

	nla_put_string(msg, NL_SHELL_RUN_CMD_RESP, cmd_resp);
	genlmsg_end(msg, hdr);

	nrc_shell_release();

	return genlmsg_reply(msg, info);
}

static int nrc_shell_run_raw(struct sk_buff *skb, struct genl_info *info)
{
	char *cmd = NULL;
	char cmd_resp[512] = {};
	struct sk_buff *msg, *wim_skb, *wim_resp;
	void *hdr;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	if (NRC_DRV_IS_NOT_RUNNING(hdev)) {
		ERR("Device is not running");
		return -EIO;
	}
	if (!nrc_access_vif(nrc_nw)) {
		ERR("Can't send command");
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_SHELL_RUN_CMD_RAW);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_SHELL_RUN_CMD_RAW])
		cmd = nla_data(info->attrs[NL_SHELL_RUN_CMD_RAW]);

	if (!nrc_shell_try_acquire()) {
		ERR("nrc_shell_run_raw: busy, rejecting concurrent request");
		strcpy(cmd_resp, "Failed");
		nla_put_string(msg, NL_SHELL_RUN_CMD_RESP_RAW, cmd_resp);
		genlmsg_end(msg, hdr);
		return genlmsg_reply(msg, info);
	}
	if (!cmd) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EINVAL;
	}

	if (tlv_len(nla_len(info->attrs[NL_SHELL_RUN_CMD_RAW])) >
	    WIM_MAX_SIZE) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EMSGSIZE;
	}

	wim_skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_SHELL_RAW, WIM_MAX_SIZE);
	if (!wim_skb) {
		nlmsg_free(msg);
		nrc_shell_release();
		return -EINVAL;
	}

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_SHELL_CMD, strlen(cmd) + 1,
				    cmd);
	if (nrc_hal_ops_wim_send_sync(wim_skb, (WIM_RESP_TIMEOUT * 300), false,
				      &wim_resp))
		wim_resp = NULL;
	if (wim_resp) {
		struct wim *wim = (struct wim *)wim_resp->data;
		if (wim->cmd == WIM_CMD_SHELL_RAW) {
			/* RAW is binary: use the whole buffer, no NUL */
			ssize_t copy_len = nrc_wim_resp_tlv_copy(
				wim_resp, cmd_resp, sizeof(cmd_resp));

			/* A rejected response is reported as a failure */
			if (copy_len < 0)
				nla_put_string(msg, NL_SHELL_RUN_CMD_RESP_RAW,
					       "Failed");
			else
				nla_put(msg, NL_SHELL_RUN_CMD_RESP_RAW,
					copy_len, cmd_resp);
		}
		/* Track WIM response SKB free with parsed cmd/event */
		NRC_SKB_TRACK_WIM_FREE(hdev, wim_resp, wim->cmd, wim->event,
				       true, false);
	} else {
		strcpy(cmd_resp, "Failed");
		nla_put_string(msg, NL_SHELL_RUN_CMD_RESP_RAW, cmd_resp);
	}

	genlmsg_end(msg, hdr);

	nrc_shell_release();

	return genlmsg_reply(msg, info);
}


/* cli_app_get_info - api for cli application
 *
 * Return: rssi & snr
 */
static int cli_app_get_info(struct sk_buff *skb, struct genl_info *info)
{
	char *cmd = NULL;
	char cmd_resp[512];
	struct sk_buff *msg;
	void *hdr;
	int total_count = 0;
	int start_point = 0;
	const int max_number_per_response = 20;
	char *str = NULL;
	int i = 0;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	memset(cmd_resp, 0x0, sizeof(cmd_resp));

	if (!nrc_access_vif(nrc_nw)) {
		ERR("Can't send command");
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_SHELL_RUN_CMD);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_SHELL_RUN_CMD])
		cmd = nla_data(info->attrs[NL_SHELL_RUN_CMD]);

	if (!cmd) {
		nlmsg_free(msg);
		return -EINVAL;
	}

	/* the statistics are always kept: start and stop only frame a report */
	if (strcmp(cmd, "show signal -sr -num") == 0) {
		total_count = nrc_stats_report_count();
		scnprintf(cmd_resp, sizeof(cmd_resp), "%d,%d", total_count,
			  max_number_per_response);
	} else if (strcmp(cmd, "show signal stop") == 0) {
		scnprintf(cmd_resp, sizeof(cmd_resp), "okay");
	} else {
		str = strrchr(cmd, ' ');
		if (!str) {
			nlmsg_free(msg);
			return -EINVAL;
		}
		for (i = 1; str[i] != '\0'; ++i)
			start_point = start_point * 10 + str[i] - '0';

		nrc_stats_report(nrc_nw, cmd_resp, sizeof(cmd_resp),
				 start_point, max_number_per_response);
	}
	nla_put_string(msg, NL_SHELL_RUN_CMD_RESP, cmd_resp);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

static int cmd_to_argc_argv(const char *str, int *argc, char ***argv)
{
	int i, j, len, n;
	char **res, *p;

	/* count the number of arguments */
	len = strlen(str);
	for (i = n = 0; i < len;) {
		while (i < len && str[i] == ' ')
			i++;
		if (i == len)
			break;
		n++;
		while (i < len && str[i] != ' ')
			i++;
	}

	if (n == 0)
		return -1;

	/* allocate space for argv (extra slot to store base pointer for kfree) */
	res = (char **)kmalloc((n + 2) * sizeof(char *), GFP_KERNEL);
	if (!res)
		return -1;

	/* fill argv with pointers to arguments */
	p = (char *)kmalloc(len + 1, GFP_KERNEL);
	if (!p) {
		kfree(res);
		return -1;
	}
	strcpy(p, str);
	for (i = j = 0; i < len;) {
		while (i < len && p[i] == ' ')
			p[i++] = '\0';
		if (i == len)
			break;
		res[j++] = p + i;
		while (i < len && p[i] != ' ')
			i++;
	}
	res[j] = NULL;
	res[j + 1] = p; /* base pointer of string buffer for kfree */

	/* set argc and argv */
	*argc = n;
	*argv = res;

	return 0;
}

static int cli_app_driver_cmd(struct sk_buff *skb, struct genl_info *info)
{
	char *cmd = NULL;
	char cmd_resp[512];
	struct sk_buff *msg;
	void *hdr;
	int argc;
	char **argv;
	struct nrc_hif_device *hdev;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	memset(cmd_resp, 0x0, sizeof(cmd_resp));

	if (!nrc_access_vif(nrc_nw)) {
		ERR("Can't send command");
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_CLI_APP_DRIVER_CMD);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_CLI_APP_DRIVER_CMD])
		cmd = nla_data(info->attrs[NL_CLI_APP_DRIVER_CMD]);

	if (!cmd) {
		nlmsg_free(msg);
		return -EINVAL;
	}

	DBG_CAPI("%s %s", __func__, cmd);

	if (cmd_to_argc_argv(cmd, &argc, &argv) == -1) {
		ERR("Failed to convert string to argc and argv");
		nlmsg_free(msg);
		return -EBUSY;
	}

	if (strcmp(argv[0], "set") == 0) {
		if (argc == 3 && strcmp(argv[1], "ampdu_mode") == 0) {
			if (strcmp(argv[2], "disable") == 0) {
				nrc_nw->params->ampdu_mode = NRC_AMPDU_DISABLE;
			} else if (strcmp(argv[2], "manual") == 0) {
				nrc_nw->params->ampdu_mode = NRC_AMPDU_MANUAL;
			} else if (strcmp(argv[2], "auto") == 0) {
				nrc_nw->params->ampdu_mode = NRC_AMPDU_AUTO;
			}
			snprintf(cmd_resp, sizeof(cmd_resp), "success");
		} else if (nrc_nw->params->idle_mode && argc == 3 &&
			   strcmp(argv[1], "idle_mode") == 0) {
			if (strcmp(argv[2], "disable") == 0) {
				INFO("Disable idle mode for test");
				nrc_idle_mode_set_state(nrc_nw, false);
			} else if (strcmp(argv[2], "enable") == 0) {
				INFO("Enable idle mode for test");
				nrc_idle_mode_set_state(nrc_nw, true);
			}
			snprintf(cmd_resp, sizeof(cmd_resp), "success");
		} else if (argc == 5 && strcmp(argv[1], "bss_max_idle") == 0) {
			/* set bss_max_idle {vif_id} {1000 TU} {1: no USF convert} */
			int vif_id, max_idle, no_usf;
			bool s1g = nrc_mac_is_s1g(nrc_nw->hdev);

			if (kstrtoint(argv[2], 10, &vif_id) < 0 ||
			    kstrtoint(argv[3], 10, &max_idle) < 0 ||
			    kstrtoint(argv[4], 10, &no_usf) < 0 || vif_id < 0 ||
			    vif_id >= NR_NRC_VIF || !nrc_nw->vif[vif_id] ||
			    no_usf < 0 || no_usf > 1 || max_idle <= 0 ||
			    max_idle > (s1g ? S1G_UNSCALED_INTERVAL_MAX * 10000 :
					      __UINT16_MAX__)) {
				snprintf(cmd_resp, sizeof(cmd_resp), "fail");
			} else {
				/* raw value: nrc_mac_sta_state() converts it per STA */
				to_i_vif(nrc_nw->vif[vif_id])->max_idle_period =
					max_idle;
				if (s1g)
					nrc_mac_set_no_convert_usf(no_usf);
				snprintf(cmd_resp, sizeof(cmd_resp), "success");
			}
		} else if (argc == 3 &&
			   strcmp(argv[1], "mesh_rssi_threshold") == 0) {
			int rssi;

			if (kstrtoint(argv[2], 10, &rssi) < 0 ||
			    nrc_stats_set_mesh_rssi_threshold(rssi) < 0)
				snprintf(cmd_resp, sizeof(cmd_resp), "fail");
			else
				snprintf(cmd_resp, sizeof(cmd_resp), "success");
		} else {
			snprintf(cmd_resp, sizeof(cmd_resp), "fail");
		}
	} else if (strcmp(argv[0], "show") == 0) {
		if (argc < 2) {
			snprintf(cmd_resp, sizeof(cmd_resp), "fail");
		} else if (strcmp(argv[1], "ps_conf") == 0) {
			snprintf(cmd_resp, sizeof(cmd_resp), "%s",
				 nrc_nw->params->power_save > 0 ? "ENABLE" :
								  "DISABLE");
		} else if (strcmp(argv[1], "ps_status") == 0) {
			snprintf(cmd_resp, sizeof(cmd_resp), "%s",
				 NRC_PS_STATE_STR(nrc_nw->hdev));
		} else if (strcmp(argv[1], "scan_status") == 0) {
			snprintf(cmd_resp, sizeof(cmd_resp), "%s",
				 nrc_mac_get_scan_status_str(nrc_nw));
		} else if (strcmp(argv[1], "idle_mode") == 0) {
			snprintf(cmd_resp, sizeof(cmd_resp), "%s",
				 nrc_idle_mode_get_state(nrc_nw) ?
					 "IDLE" : "NO IDLE");
		} else {
			snprintf(cmd_resp, sizeof(cmd_resp), "fail");
		}
	} else {
		snprintf(cmd_resp, sizeof(cmd_resp), "fail");
	}
	kfree(argv[argc + 1]); /* free string buffer stored by cmd_to_argc_argv */
	kfree(argv);

	nla_put_string(msg, NL_CLI_APP_DRIVER_CMD_RESP, cmd_resp);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

static int nl_apf_set_enable(struct sk_buff *skb, struct genl_info *info)
{
	void *param = NULL;
	int ret;
	struct sk_buff *msg;
	void *hdr;

	int enable;

	if (NRC_DRV_IS_NOT_RUNNING(nrc_nw->hdev)) {
		ERR("the target device cannot respond while deep sleep");
		return -EIO;
	}

	if (!nrc_access_vif(nrc_nw)) {
		DBG_CAPI("%s Can't send command", __func__);
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_APF_SET_ENABLE);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_APF_PARAM_ENABLE])
		param = nla_data(info->attrs[NL_APF_PARAM_ENABLE]);

	if (!param ||
	    nla_len(info->attrs[NL_APF_PARAM_ENABLE]) < (int)sizeof(int)) {
		ERR("invalid enable attribute");
		nlmsg_free(msg);
		return -EINVAL;
	}

	enable = *(int *)param;

	DBG_CAPI("%s %d", __func__, enable);

	ret = nrc_apf_set_enable(nrc_nw, enable);

	nla_put_s32(msg, NL_APF_PARAM_ENABLE, ret);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

static int nl_apf_get_enable(struct sk_buff *skb, struct genl_info *info)
{
	int ret;
	struct sk_buff *msg;
	void *hdr;

	int enable;

	if (NRC_DRV_IS_NOT_RUNNING(nrc_nw->hdev)) {
		ERR("the target device cannot respond while deep sleep");
		return -EIO;
	}

	if (!nrc_access_vif(nrc_nw)) {
		DBG_CAPI("%s Can't send command", __func__);
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_APF_GET_ENABLE);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	ret = nrc_apf_get_enable(nrc_nw, &enable);
	if (ret < 0) {
		enable = 0;
	}

	DBG_CAPI("%s %d", __func__, enable);

	nla_put_s32(msg, NL_APF_PARAM_ENABLE, enable);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

static int nl_apf_get_cap(struct sk_buff *skb, struct genl_info *info)
{
	int maxlen, version;
	struct sk_buff *msg;
	void *hdr;

	if (NRC_DRV_IS_NOT_RUNNING(nrc_nw->hdev)) {
		ERR("the target device cannot respond while deep sleep");
		return -EIO;
	}

	if (!nrc_access_vif(nrc_nw)) {
		DBG_CAPI("%s Can't send command", __func__);
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_APF_GET_CAPABILITIES);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	maxlen = nrc_apf_get_maxlen(nrc_nw);

	DBG_CAPI("%s (maxlen:%d)", __func__, maxlen);

	if (maxlen <= 0) {
		maxlen = 0;
	}

	version = nrc_apf_get_version(nrc_nw);

	DBG_CAPI("%s (version:%d)", __func__, version);

	if (version <= 0) {
		version = 0;
	}

	nla_put_s64(msg, NL_APF_PARAM_CAP, (s64)maxlen << 32 | version,
		    NL_NRC_PAD);

	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}

static int nl_apf_set_filter(struct sk_buff *skb, struct genl_info *info)
{
	void *param = NULL;
	int ret;
	struct sk_buff *msg;
	void *hdr;

	struct apf_filter *filter;

	if (NRC_DRV_IS_NOT_RUNNING(nrc_nw->hdev)) {
		ERR("the target device cannot respond while deep sleep");
		return -EIO;
	}

	if (!nrc_access_vif(nrc_nw)) {
		DBG_CAPI("%s Can't send command", __func__);
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_APF_SET_PACKET_FILTER);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	if (info->attrs[NL_APF_PARAM_FILTER])
		param = nla_data(info->attrs[NL_APF_PARAM_FILTER]);

	if (!param || nla_len(info->attrs[NL_APF_PARAM_FILTER]) <
			      (int)sizeof(struct apf_filter)) {
		ERR("filter attribute too short");
		nlmsg_free(msg);
		return -EINVAL;
	}

	filter = kmalloc(sizeof(struct apf_filter), GFP_KERNEL);
	if (!filter) {
		nlmsg_free(msg);
		return -ENOMEM;
	}

	memcpy(filter, param, sizeof(struct apf_filter));

	/* Bound the caller-supplied length/offset to the filter data buffer */
	if (filter->len < 0 || filter->len > MAX_APF_LEN ||
	    filter->offset < 0 || filter->offset > MAX_APF_LEN) {
		ERR("filter offset %d / len %d out of range", filter->offset,
		    filter->len);
		kfree(filter);
		nlmsg_free(msg);
		return -EINVAL;
	}

	DBG_CAPI("%s (len:%d, offset:%d)", __func__, filter->len,
		 filter->offset);

	ret = nrc_apf_set_packet_filter(nrc_nw, filter->data, filter->len);

	filter->len = ret;

	nla_put(msg, NL_APF_PARAM_FILTER, sizeof(struct apf_filter), filter);
	genlmsg_end(msg, hdr);

	kfree(filter);

	return genlmsg_reply(msg, info);
}

static int nl_apf_get_filter(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *msg;
	void *hdr;

	void *param = NULL;
	int ret;
	struct apf_filter *filter;
	int max_len;

	if (NRC_DRV_IS_NOT_RUNNING(nrc_nw->hdev)) {
		ERR("the target device cannot respond while deep sleep");
		return -EIO;
	}

	if (!nrc_access_vif(nrc_nw)) {
		DBG_CAPI("%s Can't send command", __func__);
		return -EIO;
	}

	msg = genlmsg_new(GENLMSG_DEFAULT_SIZE, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_APF_GET_PACKET_FILTER);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	DBG_CAPI("%s", __func__);

	if (info->attrs[NL_APF_PARAM_FILTER])
		param = nla_data(info->attrs[NL_APF_PARAM_FILTER]);

	if (!param || nla_len(info->attrs[NL_APF_PARAM_FILTER]) <
			      (int)sizeof(struct apf_filter)) {
		ERR("filter attribute too short");
		nlmsg_free(msg);
		return -EINVAL;
	}

	filter = kmalloc(sizeof(struct apf_filter), GFP_KERNEL);
	if (!filter) {
		nlmsg_free(msg);
		return -ENOMEM;
	}

	memcpy(filter, param, sizeof(struct apf_filter));

	/* Bound the caller-supplied length/offset to the filter data buffer */
	max_len = nrc_apf_get_maxlen(nrc_nw);
	if (filter->len < 0 || filter->len > MAX_APF_LEN ||
	    filter->offset < 0 || filter->offset > MAX_APF_LEN ||
	    max_len <= 0 ||
	    (u64)filter->offset + (u64)filter->len > (u64)max_len) {
		ERR("filter offset %d / len %d out of range (max %d)",
		    filter->offset, filter->len, max_len);
		kfree(filter);
		nlmsg_free(msg);
		return -EINVAL;
	}

	DBG_CAPI("%s (offset:%d, len:%d)", __func__, filter->offset,
		 filter->len);

	ret = nrc_apf_read_packet_filter(nrc_nw, filter->offset, filter->data,
					 filter->len);

	filter->len = ret;

	nla_put(msg, NL_APF_PARAM_FILTER, sizeof(struct apf_filter), filter);
	genlmsg_end(msg, hdr);

	kfree(filter);

	return genlmsg_reply(msg, info);
}

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int nrc_mic_scan(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *msg, *wim_skb, *wim_resp;
	struct wim_channel_1m_param channel = {};
	struct wim_channel_1m_param resp = {};
	bool rejected = true;
	struct nrc_hif_device *hdev;
	void *hdr;
	s64 span, count64;
	int count;

	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR("HIF device not available from HAL");
		return -ENODEV;
	}

	/* Both channel bounds are required */
	if (!info->attrs[NL_MIC_SCAN_CHANNEL_START] ||
	    !info->attrs[NL_MIC_SCAN_CHANNEL_END]) {
		ERR("missing channel range attribute");
		return -EINVAL;
	}

	channel.channel_start =
		nla_get_s32(info->attrs[NL_MIC_SCAN_CHANNEL_START]);
	channel.channel_end = nla_get_s32(info->attrs[NL_MIC_SCAN_CHANNEL_END]);

	/*
	 * count scales the WIM timeout below, so bound it before the
	 * multiplication overflows. Do this before allocating the request
	 * so a rejected range does not leak the SKB.
	 */
	span = (s64)channel.channel_end - channel.channel_start;
	count64 = div_s64(span, 10);
	if (span < 0 || count64 > (s64)INT_MAX / ((s64)WIM_RESP_TIMEOUT * 10)) {
		ERR("channel range %d-%d out of range", channel.channel_start,
		    channel.channel_end);
		return -EINVAL;
	}
	count = (int)count64;

	/*
	 * The allocation budget excludes the WIM TLV header, so reserve
	 * tlv_len(). The TLV carries the parameter struct only: struct
	 * wim_channel_1m is the WIM_DECLARE() wrapper and is four bytes
	 * larger, so using it as the length read past the local.
	 */
	wim_skb = nrc_hal_ops_wim_alloc_skb(WIM_CMD_MIC_SCAN,
					    tlv_len(sizeof(channel)));

	if (!wim_skb)
		return -EINVAL;
	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_CCA_1M, sizeof(channel),
				    &channel);

	if (nrc_hal_ops_wim_send_sync(wim_skb, (WIM_RESP_TIMEOUT * 10 * count),
				      false, &wim_resp))
		wim_resp = NULL;

	if (wim_resp) {
		struct wim *wim = (struct wim *)wim_resp->data;

		if (wim->cmd == WIM_CMD_MIC_SCAN) {
			/* Only a full-size value is a bitmap: a short or
			 * rejected one is not a "no busy channel" answer */
			if (nrc_wim_resp_tlv_copy(wim_resp, &resp, sizeof(resp)) ==
			    (ssize_t)sizeof(resp))
				rejected = false;
		}
		/* Track WIM response SKB free with parsed cmd/event */
		NRC_SKB_TRACK_WIM_FREE(hdev, wim_resp, wim->cmd, wim->event,
				       true, false);
	}

	/* No reply, another command's reply or a short value is an error,
	 * not the zero bitmap that resp starts as */
	if (!wim_resp)
		return -ETIMEDOUT;
	if (rejected)
		return -EMSGSIZE;

	msg = genlmsg_new(NLMSG_DEFAULT_SIZE - GENL_HDRLEN, GFP_KERNEL);
	if (!msg)
		return -ENOMEM;
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq, &nrc_nl_fam,
			  0 /*no flags*/, NL_MIC_SCAN);
	if (!hdr) {
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	nla_put_u32(msg, NL_MIC_SCAN_CHANNEL_BITMAP, resp.cca_bitmap);
	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info);
}
#endif /* CONFIG_NRC7394_DEBUG */

/* Shortest legal 802.11 frame (ACK/CTS): frame control + duration + RA */
#define NRC_MIN_80211_FRAME_LEN 10

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static int nrc_inject_frame(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *buffer;
	uint8_t *frame;
	int length, frame_len;

	/* The frame buffer attribute is required */
	if (!info->attrs[NL_FRAME_INJECTION_BUFFER]) {
		ERR("missing frame buffer attribute");
		return -EINVAL;
	}

	length = nla_len(info->attrs[NL_FRAME_INJECTION_BUFFER]);
	frame_len = length - 1;

	/*
	 * The payload carries a trailing NUL, so the injected frame is
	 * length - 1 bytes. Bound it by both the shortest legal 802.11 frame
	 * and the maximum frame size: the lower bound avoids a skb_put()
	 * underflow and a short read of the frame control field, the upper
	 * bound avoids an unbounded caller-driven allocation.
	 */
	if (frame_len < NRC_MIN_80211_FRAME_LEN ||
	    frame_len > IEEE80211_MAX_FRAME_LEN) {
		ERR("invalid injected frame length %d", frame_len);
		return -EINVAL;
	}

	buffer = dev_alloc_skb(nrc_nw->hw->extra_tx_headroom + length);
	if (!buffer) {
		ERR("Failed to allocate SKB for frame injection");
		return -ENOMEM;
	}
	/* Track FRAME SKB allocation (TX path) */
	NRC_SKB_TRACK_ALLOC(nrc_nw->hdev, buffer, HIF_TYPE_FRAME, false, false);
	skb_reserve(buffer, nrc_nw->hw->extra_tx_headroom);
	frame = skb_put(buffer, frame_len);
	/*
	 * Injected frame data is binary; use a bounded memcpy sized by the
	 * destination rather than a NUL-string copy driven by the source.
	 */
	nla_memcpy(frame, info->attrs[NL_FRAME_INJECTION_BUFFER], frame_len);

	nrc_hal_ops_xmit_injected_frame(NULL, NULL, buffer);

	return 0;
}
#endif /* CONFIG_NRC7394_DEBUG */

static int nrc_set_ie(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *wim_skb;
	struct wim_set_ie_param ie = {0};
	struct nlattr *data_attr;

	/* All attributes are required; reject the request if any is missing */
	if (!info->attrs[NL_SET_IE_EID] || !info->attrs[NL_SET_IE_LENGTH] ||
	    !info->attrs[NL_SET_IE_DATA]) {
		ERR("missing required attribute");
		return -EINVAL;
	}

	data_attr = info->attrs[NL_SET_IE_DATA];
	ie.eid = nla_get_u16(info->attrs[NL_SET_IE_EID]);
	ie.length = nla_get_u8(info->attrs[NL_SET_IE_LENGTH]);

	/*
	 * An IE payload is binary and may contain NUL bytes, so copy by the
	 * caller-supplied length instead of as a string. Reject an attribute
	 * larger than the destination as malformed; the one extra byte is the
	 * trailing NUL the existing senders append to a full-size IE.
	 */
	if ((int)ie.length > nla_len(data_attr) ||
	    nla_len(data_attr) > (int)sizeof(ie.data) + 1) {
		ERR("IE length %u / attribute %d out of range", ie.length,
		    nla_len(data_attr));
		return -EINVAL;
	}

	nla_memcpy(ie.data, data_attr, ie.length);

	wim_skb = nrc_hal_ops_wim_alloc_skb(
		WIM_CMD_SET_IE, tlv_len(sizeof(struct wim_set_ie_param)));

	if (!wim_skb)
		return -EINVAL;

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_IE_PARAM,
				    sizeof(struct wim_set_ie_param), &ie);
	nrc_hal_ops_wim_send(wim_skb, GFP_KERNEL);

	return 0;
}

static int nrc_set_sae(struct sk_buff *skb, struct genl_info *info)
{
	struct sk_buff *wim_skb;
	struct wim_set_sae_param sae = {0};
	struct nlattr *data_attr;

	/* All attributes are required; reject the request if any is missing */
	if (!info->attrs[NL_SET_SAE_EID] || !info->attrs[NL_SET_SAE_LENGTH] ||
	    !info->attrs[NL_SET_SAE_DATA]) {
		ERR("missing required attribute");
		return -EINVAL;
	}

	data_attr = info->attrs[NL_SET_SAE_DATA];
	sae.eid = nla_get_u16(info->attrs[NL_SET_SAE_EID]);
	sae.length = nla_get_u16(info->attrs[NL_SET_SAE_LENGTH]);

	/*
	 * SAE commit/confirm payloads are binary and routinely contain NUL
	 * bytes, so copy by the caller-supplied length instead of as a string.
	 * Reject an attribute larger than the destination as malformed; the one
	 * extra byte is the trailing NUL the existing senders append.
	 */
	if (sae.length > sizeof(sae.data) ||
	    (int)sae.length > nla_len(data_attr) ||
	    nla_len(data_attr) > (int)sizeof(sae.data) + 1) {
		ERR("SAE length %u / attribute %d out of range", sae.length,
		    nla_len(data_attr));
		return -EINVAL;
	}

	nla_memcpy(sae.data, data_attr, sae.length);

	wim_skb = nrc_hal_ops_wim_alloc_skb(
		WIM_CMD_SET_SAE, tlv_len(sizeof(struct wim_set_sae_param)));

	if (!wim_skb)
		return -EINVAL;

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, WIM_TLV_SAE_PARAM,
				    sizeof(struct wim_set_sae_param), &sae);
	nrc_hal_ops_wim_send(wim_skb, GFP_KERNEL);

	return 0;
}

static int nrc_auto_ba_toggle(struct sk_buff *skb, struct genl_info *info)
{
	struct nrc *nw = nrc_nw;
	bool toggle;

	if (!nw || !nw->params || !info->attrs[NL_AUTO_BA_ON]) {
		ERR("invalid params or missing attribute");
		return -EINVAL;
	}

	toggle = nla_get_u8(info->attrs[NL_AUTO_BA_ON]) ? true : false;

	if (toggle)
		nw->params->ampdu_mode = NRC_AMPDU_AUTO;
	else
		nw->params->ampdu_mode = NRC_AMPDU_MANUAL;

	INFO("Auto BA session feature %s",
	     (nw->params->ampdu_mode == NRC_AMPDU_AUTO) ? "ON" : "OFF");

	return 0;
}

/*
 * Every operation needs CAP_NET_ADMIN and validates against nl_umac_policy;
 * extra designated initializers may follow.
 */
#define NRC_NL_OP(_cmd, _doit, ...)                                         \
	{ .cmd = (_cmd), .doit = (_doit), .flags = GENL_ADMIN_PERM,        \
	  NRC_GENL_OP_POLICY(nl_umac_policy), __VA_ARGS__ }
#define NRC_NL_OP_NOSTRICT(_cmd, _doit)                                     \
	{ .cmd = (_cmd), .doit = (_doit), .flags = GENL_ADMIN_PERM,        \
	  NRC_GENL_OP_POLICY_NOSTRICT(nl_umac_policy) }

static const struct genl_ops nl_umac_nl_ops[] = {
	NRC_NL_OP_NOSTRICT(NL_WFA_CAPI_SEND_ADDBA, capi_sta_send_addba),
	NRC_NL_OP_NOSTRICT(NL_WFA_CAPI_SEND_DELBA, capi_sta_send_delba),
	NRC_NL_OP(NL_SHELL_RUN, nrc_shell_run),
	NRC_NL_OP(NL_CLI_APP_GET_INFO, cli_app_get_info,
		  .internal_flags = NRC_FLAG_NO_NEED_PS),
	NRC_NL_OP(NL_CLI_APP_DRIVER, cli_app_driver_cmd,
		  .internal_flags = NRC_FLAG_NO_NEED_PS),
	NRC_NL_OP(NL_APF_SET_ENABLE, nl_apf_set_enable),
	NRC_NL_OP(NL_APF_GET_ENABLE, nl_apf_get_enable),
	NRC_NL_OP(NL_APF_GET_CAPABILITIES, nl_apf_get_cap),
	NRC_NL_OP(NL_APF_SET_PACKET_FILTER, nl_apf_set_filter),
	NRC_NL_OP(NL_APF_GET_PACKET_FILTER, nl_apf_get_filter),
	NRC_NL_OP(NL_SET_IE, nrc_set_ie),
	NRC_NL_OP(NL_SET_SAE_DATA, nrc_set_sae),
	NRC_NL_OP(NL_SHELL_RUN_RAW, nrc_shell_run_raw),
	NRC_NL_OP(NL_AUTO_BA_TOGGLE, nrc_auto_ba_toggle),
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
	/* debug and certification test only */
	NRC_NL_OP(NL_WFA_CAPI_STA_GET_INFO, capi_sta_get_info),
	NRC_NL_OP(NL_WFA_CAPI_STA_SET_11N, capi_sta_set_11n),
	NRC_NL_OP(NL_WFA_CAPI_BSS_MAX_IDLE, capi_bss_max_idle),
	NRC_NL_OP(NL_WFA_CAPI_BSS_MAX_IDLE_OFFSET, capi_bss_max_idle_offset),
	NRC_NL_OP(NL_TEST_MMIC_FAILURE, test_mmic_failure),
	NRC_NL_OP(NL_SHELL_RUN_SIMPLE, nrc_shell_run_simple),
	NRC_NL_OP(NL_MGMT_FRAME_INJECTION, nrc_inject_mgmt_frame),
	NRC_NL_OP(NL_HALOW_SET_DUT, halow_set_dut),
	NRC_NL_OP(NL_MIC_SCAN, nrc_mic_scan),
	NRC_NL_OP(NL_FRAME_INJECTION, nrc_inject_frame),
#endif /* CONFIG_NRC7394_DEBUG */
};

int nrc_netlink_init(struct nrc *nw)
{
	int rc = 0;

	/*
	 * Publish nw before the family is registered. Once registration
	 * returns, a request can arrive immediately and the handlers
	 * dereference nrc_nw.
	 */
	nrc_nw = nw;

	nrc_nl_fam.ops = nl_umac_nl_ops;
	nrc_nl_fam.n_ops = ARRAY_SIZE(nl_umac_nl_ops);
	rc = genl_register_family(&nrc_nl_fam);

	if (rc) {
		ERR("genl_register_family() is failed (%d).", rc);
		nrc_nw = NULL;
		return rc;
	}

	return 0;
}

void nrc_netlink_exit(void)
{
	genl_unregister_family(&nrc_nl_fam);
	nrc_nw = NULL;
}
