// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * TX/RX routines
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/bitfield.h>

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Common directory headers - Interfaces */
#include "nrc-vendor.h"

/* Local module headers */
#include "nrc-mac80211.h"
#include "nrc-twt-sched.h"
#include "nrc-mac80211-twt.h"
#include "nrc-hal-core-interface.h"
#include "nrc-wim-wlan.h"

static void nrc_mac_add_twt_setup(struct ieee80211_hw *hw, struct ieee80211_sta *sta,
				  struct ieee80211_twt_setup *twt);
static void nrc_mac_twt_teardown_request(struct ieee80211_hw *hw,
					 struct ieee80211_sta *sta, u8 flowid);

static char *setup_cmd_to_str[] = {
	"REQUEST", "SUGGEST",	"DEMAND",  "GROUPING",
	"ACCEPT",  "ALTERNATE", "DICTATE", "REJECT",
};

static void
twt_vendor_ie_fill(struct ieee80211_twt_setup_vendor_ie *twt_vendor_ie, u64 sp)
{
	twt_vendor_ie->v.element_id = WLAN_EID_VENDOR_SPECIFIC;
	twt_vendor_ie->v.len = sizeof(*twt_vendor_ie) - 2;
	twt_vendor_ie->v.oui[0] = 0xFC;
	twt_vendor_ie->v.oui[1] = 0xFF;
	twt_vendor_ie->v.oui[2] = 0xAA;
	twt_vendor_ie->v.oui_type = NRC_SUBCMD_TWT_VENDOR_IE;
	twt_vendor_ie->sp = cpu_to_le64(sp);
}

static bool twt_setup_in_progress(struct nrc *nw, struct ieee80211_sta *sta,
				  struct ieee80211_twt_setup *twt)
{
	struct nrc_sta *i_sta = to_i_sta(sta);
	s8 flowid;
	bool ret = false;

	flowid = i_sta->twt.assoc_flowid - 1;

	if (flowid >= 0) {
		ret = true;
	}

	return ret;
}

static void twt_setup_assoc_info_save(struct nrc *nw, struct ieee80211_sta *sta,
				      struct ieee80211_twt_setup *twt)
{
	struct ieee80211_twt_params *twt_agrt = (void *)twt->params;
	u16 req_type = le16_to_cpu(twt_agrt->req_type);
	u8 flowid = FIELD_GET(IEEE80211_TWT_REQTYPE_FLOWID, req_type);

	struct nrc_sta *i_sta = to_i_sta(sta);
	struct nrc_twt_flow *flow;

	/* flowid comes from the air (0..7): only flow[0..MAX-1] exist */
	if (flowid >= NRC_MAX_STA_TWT_AGRT) {
		WARN_MAC("TWT: AssocReq flowid %u not supported, not answered",
			 flowid);
		return;
	}
	i_sta->twt.assoc_flowid = flowid + 1;
	flow = &i_sta->twt.flow[flowid];

	flow->twt_ie.control = twt->control;
	memcpy(&flow->twt_ie.params, twt_agrt,
	       sizeof(struct ieee80211_twt_params));
}

static int
twt_setup_assoc_info_restore(struct nrc *nw, struct ieee80211_sta *sta,
			     struct ieee80211_twt_setup_assoc_ie *twt_ie)
{
	struct nrc_sta *i_sta = to_i_sta(sta);
	struct nrc_twt_flow *flow;
	s8 flowid;
	int ret = -1;

	flowid = i_sta->twt.assoc_flowid - 1;
	if (flowid < 0 || flowid >= NRC_MAX_STA_TWT_AGRT) {
		ERR("No associated TWT");
		goto done;
	}

	flow = &i_sta->twt.flow[flowid];

	memcpy(twt_ie, &flow->twt_ie,
	       sizeof(struct ieee80211_twt_setup_assoc_ie));

	/* The TWT IE is now in the AssocResp: no setup pending any more */
	i_sta->twt.assoc_flowid = 0;
	ret = 0;

done:
	return ret;
}

static void twt_setup_dump(struct nrc *nw, struct ieee80211_twt_setup *twt)
{
	struct nrc_twt_sched *twt_sched = nw->twt_sched;
	struct ieee80211_twt_params *twt_agrt =
		(struct ieee80211_twt_params *)twt->params;
	enum ieee80211_twt_setup_cmd cmd;
	u8 flowid, exp;
	u64 interval;
	int duration;
	u16 req_type = le16_to_cpu(twt_agrt->req_type);

	if (!twt_sched) {
		return;
	}

	if (!test_bit(TWT_DEBUG_IE_FLAG, &twt_sched->debug_flags))
		return;

	DBG_STATE("\n======================================");
	DBG_STATE("TWT DUMP");
	DBG_STATE("--------------------------------------");

	/* Dump Request Type, 2 Octets */
	DBG_STATE("%-10s : %-10s", "TYPE",
		  (req_type & IEEE80211_TWT_REQTYPE_REQUEST) ? "REQUEST" :
							       "RESPONSE");

	cmd = FIELD_GET(IEEE80211_TWT_REQTYPE_SETUP_CMD, req_type);
	DBG_STATE("%-10s : %-10s", "CMD", setup_cmd_to_str[cmd]);

	DBG_STATE("%-10s : %-10s", "OP",
		  (req_type & IEEE80211_TWT_REQTYPE_IMPLICIT) ? "IMPLICIT" :
								"EXPLICIT");

	DBG_STATE("%-10s : %-10s", "FLOW TYPE",
		  (req_type & IEEE80211_TWT_REQTYPE_FLOWTYPE) ? "UNANNOUNCE" :
								"ANNOUNCE");
	flowid = FIELD_GET(IEEE80211_TWT_REQTYPE_FLOWID, req_type);
	DBG_STATE("%-10s : %-10d", "FLOW ID", flowid);

	exp = FIELD_GET(IEEE80211_TWT_REQTYPE_WAKE_INT_EXP, req_type);
	DBG_STATE("%-10s : %-10d", "EXP", exp);

	DBG_STATE("%-10s : %-10s", "PROTECT",
		  (req_type & IEEE80211_TWT_REQTYPE_PROTECTION) ?
			  "PROTECTED" :
			  "UNPROTECTED");

	/* Dump Params */
	DBG_STATE("%-10s : %-10llu", "WAKE TIME", le64_to_cpu(twt_agrt->twt));
	DBG_STATE("%-10s : %-10u", "DURATION", twt_agrt->min_twt_dur);
	DBG_STATE("%-10s : %-10d", "MANTISSA", le16_to_cpu(twt_agrt->mantissa));

	DBG_STATE("--------------------------------------");
	interval = (u64)le16_to_cpu(twt_agrt->mantissa) << exp;
	DBG_STATE("%-10s : %llu usec, %llu TU", "INTERVAL", interval,
		  interval >> 10);
	duration = twt_agrt->min_twt_dur << 8;
	DBG_STATE("%-10s : %d usec, %d TU", "SP", duration, duration >> 10);
	DBG_STATE("--------------------------------------");
}

static void nrc_mac_tx_twt_setup(struct nrc *nw, struct ieee80211_sta *sta,
				 struct ieee80211_twt_setup *twt)
{
	int len;
	struct sk_buff *skb;
	struct ieee80211_vif *vif = to_i_sta(sta)->vif; /* the vif it came in on */
	struct ieee80211_hw *hw = nw->hw;
	struct ieee80211_mgmt *mgmt;
	struct ieee80211_twt_setup *twt_setup;
	struct ieee80211_tx_info *txi;
	struct ieee80211_tx_control control = {
		.sta = sta,
	};
	struct ieee80211_twt_setup_vendor_ie *twt_vendor_ie;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;
	u8 *da, *sa, *bssid;

	if (!vif)
		return;

	len = IEEE80211_MIN_ACTION_SIZE + 4 + 1 +
	      sizeof(struct ieee80211_twt_params); /* setup + control + param */
	len += sizeof(struct ieee80211_twt_setup_vendor_ie);
	skb = dev_alloc_skb(hw->extra_tx_headroom + len);
	if (!skb)
		return;

	/* Track FRAME SKB allocation (TX path) */
	NRC_SKB_TRACK_ALLOC(nw->hdev, skb, HIF_TYPE_FRAME, false, false);

	skb_reserve(skb, hw->extra_tx_headroom);
	mgmt = skb_put_zero(skb, len);
	mgmt->frame_control =
		cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ACTION);

	/* ap send */ /* check if sta is ap or sta */
	da = sta->addr;
	sa = vif->addr;
	bssid = vif->addr;

	memcpy(mgmt->da, da, ETH_ALEN);
	memcpy(mgmt->sa, sa, ETH_ALEN);
	memcpy(mgmt->bssid, bssid, ETH_ALEN);
	mgmt->u.action.category = WLAN_CATEGORY_S1G;
	//mgmt->u.action.u.s1g.action_code = WLAN_S1G_TWT_SETUP;
	mgmt->u.action.u.chan_switch.action_code = WLAN_S1G_TWT_SETUP;

	//twt_setup = (void *)mgmt->u.action.u.s1g.variable;
	twt_setup = (void *)mgmt->u.action.u.chan_switch.variable;
	memcpy(twt_setup, twt,
	       sizeof(*twt_setup) + sizeof(struct ieee80211_twt_params));
	twt_vendor_ie = (void *)twt_setup + sizeof(*twt_setup) +
			sizeof(struct ieee80211_twt_params);
	twt_vendor_ie_fill(twt_vendor_ie, twt_sched->sp);

	skb_set_queue_mapping(skb, IEEE80211_AC_VO);

	txi = IEEE80211_SKB_CB(skb);
	txi->control.vif = vif;

	nrc_mac_tx_process(hw, &control, skb, false);
}

void nrc_mac_rx_twt_setup(struct nrc *nw, struct ieee80211_sta *sta,
			  struct ieee80211_mgmt *mgmt)
{
	//struct ieee80211_twt_setup *twt = (void *)mgmt->u.action.u.s1g.variable;
	struct ieee80211_twt_setup *twt =
		(void *)mgmt->u.action.u.chan_switch.variable;
	struct ieee80211_twt_params *twt_agrt = (void *)twt->params;

	twt_setup_dump(nw, twt);

	if (nw->twt_responder) {
		/* prepare response */
		twt_agrt->req_type &=
			cpu_to_le16(~IEEE80211_TWT_REQTYPE_REQUEST);

		/* sanity check */

		/* call ops */
		nrc_mac_add_twt_setup(nw->hw, sta, twt);

		twt_setup_dump(nw, twt);

		nrc_mac_tx_twt_setup(nw, sta, twt);
	}
}

void nrc_mac_rx_twt_teardown(struct nrc *nw, struct ieee80211_sta *sta,
			     struct ieee80211_mgmt *mgmt)
{
	struct nrc_twt_sched *twt_sched = nw->twt_sched;
	//u8 flowid = mgmt->u.action.u.s1g.variable[0];
	u8 flowid = mgmt->u.action.u.chan_switch.variable[0];

	if (!twt_sched)
		return;

	if (test_bit(TWT_DEBUG_IE_FLAG, &twt_sched->debug_flags))
		DBG_STATE("TWT teardown Flowid : %u", flowid);

	if (!nw->twt_responder)
		return;

	if (flowid >= NRC_MAX_STA_TWT_AGRT) {
		ERR_CAT(STATE, "TWT teardown: invalid flowid %u (max %u)",
			flowid, NRC_MAX_STA_TWT_AGRT);
		return;
	}

	/*
	 * The STA sends Teardown when it ends the agreement or rejects the
	 * AssocResp TWT values (STA FW lmac_twt_parse_setup_ie/lmac_twt_stop),
	 * so the AP always drops the flow.
	 */
	nrc_mac_twt_teardown_request(nw->hw, sta, flowid);
}

void nrc_mac_rx_twt_setup_assoc_req(struct nrc *nw, struct ieee80211_sta *sta,
				    struct ieee80211_mgmt *mgmt, size_t len)
{
	u8 *ies = mgmt->u.assoc_req.variable;
	size_t ies_len;
	/* control + one individual TWT parameter set, written back below */
	const size_t twt_len = 1 + sizeof(struct ieee80211_twt_params);
	const struct element *elem;
	const struct ieee80211_twt_setup_assoc_ie *assoc_ie;
	struct ieee80211_twt_setup *twt;
	struct ieee80211_twt_params *twt_agrt;
	/* a setup frame built from the element: no pointer is derived from the
	 * bytes before it (the IE header and params are the only valid bytes) */
	u8 twt_frame[sizeof(struct ieee80211_twt_setup) +
		     sizeof(struct ieee80211_twt_params)];

	bool in_prog;

	/* No STA, or a frame shorter than the fixed Assoc Request part */
	if (!sta || len < (size_t)(ies - (u8 *)mgmt))
		goto done;
	ies_len = len - (ies - (u8 *)mgmt);

	elem = cfg80211_find_elem(WLAN_EID_S1G_TWT, ies, ies_len);
	if (elem == NULL ||
	    elem->datalen < sizeof(struct ieee80211_twt_setup_assoc_ie)) {
		goto done;
	}
	/* The element fits in ies_len; its body must hold what is read */
	if (elem->datalen < twt_len) {
		atomic_inc(&nw->drops.twt_ie_short);
		if (net_ratelimit())
			ERR("TWT IE too short (%u < %zu), ignored",
			    elem->datalen, twt_len);
		goto done;
	}
	assoc_ie = (const void *)elem->data;

	DBG_STATE("TWT IE FOUND in Assoc Req");

	/* assoc_ie points at the element body (control + params), validated above
	 * to hold a full parameter set; copy it into a local setup frame rather
	 * than casting to the bytes before the element */
	twt = (struct ieee80211_twt_setup *)twt_frame;
	memset(twt, 0, sizeof(twt_frame));
	twt->element_id = WLAN_EID_S1G_TWT;
	twt->length = sizeof(struct ieee80211_twt_setup_assoc_ie);
	twt->control = assoc_ie->control;
	memcpy(twt->params, &assoc_ie->params,
	       sizeof(struct ieee80211_twt_params));
	twt_agrt = (void *)twt->params;

	twt_setup_dump(nw, twt);

	in_prog = twt_setup_in_progress(nw, sta, twt);
	if (in_prog) {
		ERR("TWT setup is in progress");
		goto done;
	}

	/*
	 * Answer the request here: the AssocResp TWT IE must carry the setup
	 * command (ACCEPT/DICTATE/REJECT) and the target wake time, or the STA
	 * FW cannot parse it and no agreement is made.
	 */
	twt_agrt->req_type &= cpu_to_le16(~IEEE80211_TWT_REQTYPE_REQUEST);
	nrc_mac_add_twt_setup(nw->hw, sta, twt);

	twt_setup_assoc_info_save(nw, sta, twt);

done:;
}

void nrc_mac_rx_twt_setup_assoc_resp(struct nrc *nw, struct ieee80211_sta *sta,
				     struct sk_buff *skb)
{
	int ret;
	u8 *assoc_ie;
	struct ieee80211_twt_setup_assoc_ie twt_ie;
	struct ieee80211_twt_setup_vendor_ie *twt_vendor_ie;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;

	ret = twt_setup_assoc_info_restore(nw, sta, &twt_ie);
	if (ret == 0) {
		size_t room = 2 + sizeof(struct ieee80211_twt_setup_assoc_ie) +
			      sizeof(struct ieee80211_twt_setup_vendor_ie);
		if (skb_tailroom(skb) < room) {
			ERR("TWT IE not added: no tailroom in assoc resp");
			return;
		}
		DBG_STATE("TWT IE Set in Assoc Resp");
		assoc_ie = nrc_append_ie(skb, WLAN_EID_S1G_TWT,
					 sizeof(struct ieee80211_twt_setup_assoc_ie));
		memcpy(assoc_ie, &twt_ie,
		       sizeof(struct ieee80211_twt_setup_assoc_ie));
		skb_put(skb, sizeof(struct ieee80211_twt_setup_vendor_ie));
		twt_vendor_ie = (void *)assoc_ie +
				sizeof(struct ieee80211_twt_setup_assoc_ie);
		twt_vendor_ie_fill(twt_vendor_ie, twt_sched->sp);
	}
}

static int nrc_mac_check_twt_req(struct ieee80211_twt_setup *twt)
{
	struct ieee80211_twt_params *twt_agrt;
	u16 req_type;
	u64 interval, duration;
	u16 mantissa;
	u8 exp;

	twt_agrt = (struct ieee80211_twt_params *)twt->params;
	req_type = le16_to_cpu(twt_agrt->req_type);

	/* only implicit agreement supported*/
	if (!(req_type & IEEE80211_TWT_REQTYPE_IMPLICIT)) {
		DBG_MAC("Explicit TWT REQ is not supported");
		return -EOPNOTSUPP;
	}

	exp = FIELD_GET(IEEE80211_TWT_REQTYPE_WAKE_INT_EXP, req_type);
	mantissa = le16_to_cpu(twt_agrt->mantissa);
	duration = twt_agrt->min_twt_dur << 8; /* 256 us */

	interval = (u64)mantissa << exp;
	if (interval < duration) {
		DBG_MAC("Sleep interval must be longer than service duration(int:%llu, dur:%llu)\n",
			interval, duration);
		return -EOPNOTSUPP;
	}

	return 0;
}

static int nrc_mac_twt_flow_get(struct nrc *nw, struct nrc_sta *i_sta,
				struct ieee80211_twt_params *twt_agrt,
				struct nrc_twt_flow **flow)
{
	u16 type = le16_to_cpu(twt_agrt->req_type);
	u8 exp = FIELD_GET(IEEE80211_TWT_REQTYPE_WAKE_INT_EXP, type);
	u8 duration = twt_agrt->min_twt_dur;
	u16 mantissa = le16_to_cpu(twt_agrt->mantissa);
	u8 flowid = FIELD_GET(IEEE80211_TWT_REQTYPE_FLOWID, type);
	u64 interval;

	struct nrc_twt_flow *f = NULL;
	int ret = -1;

	if (flowid > NRC_MAX_STA_TWT_AGRT - 1) {
		ERR("Exceed TWT flow id (%u), max num: %u", flowid,
			 NRC_MAX_STA_TWT_AGRT);
		goto done; /* reject */
	}

	f = &i_sta->twt.flow[flowid];

	if ((i_sta->twt.flowid_mask & BIT(flowid))) {
		DBG_STATE("TWT flow id (%u) exist\n", flowid);

		if (f->duration == duration && f->mantissa == mantissa &&
		    f->exp == exp) {
			DBG_STATE("Same TWT Param");
			goto done; /* same accept */
		}

		f = NULL;
		goto done; /* reject */
	}

	memset(f, 0, sizeof(*f));
	f->id = flowid;
	f->duration = duration;
	f->mantissa = mantissa;
	f->exp = exp;

	interval = (u64)(mantissa) << exp;

	DBG_STATE("Flowid:%u Duration:%u, Interval:(man:%u, exp:%u = %llu)",
		  flowid, duration, mantissa, exp, interval);

	ret = 0; /* accept */
done:
	*flow = f;
	return ret;
}

static void nrc_mac_add_twt_setup(struct ieee80211_hw *hw, struct ieee80211_sta *sta,
				  struct ieee80211_twt_setup *twt)
{
	struct ieee80211_twt_params *twt_agrt = (void *)twt->params;
	enum ieee80211_twt_setup_cmd ret_setup_cmd = TWT_SETUP_CMD_REJECT;
	//enum ieee80211_twt_setup_cmd sta_setup_cmd = FIELD_GET(IEEE80211_TWT_REQTYPE_SETUP_CMD, req_type);

	struct nrc *nw = hw->priv;
	struct nrc_sta *i_sta = to_i_sta(sta);
	struct nrc_twt_flow *flow = NULL;

	int ret = 0;

	DBG_STATE("TWT Setup from %pM (%d)\n", sta->addr, sta->aid);

	if (nrc_mac_check_twt_req(twt))
		goto out;

	ret = nrc_mac_twt_flow_get(nw, i_sta, twt_agrt, &flow);

	if (ret == 0) {
		ret = nrc_twt_sched_entry_add(nw, i_sta, flow);
	} else {
		if (flow) {
			ret = 0;
			/* TODO: need to update Wake Time? */
		} else {
			goto out;
		}
	}

	switch (ret) {
	case 0:
		DBG_STATE("TWT ACCEPT");
		ret_setup_cmd = TWT_SETUP_CMD_ACCEPT;

		twt_agrt->twt = cpu_to_le64(flow->twt);
		break;
	case 1:
		DBG_STATE("TWT DICTATE");
		ret_setup_cmd = TWT_SETUP_CMD_DICTATE;

		twt_agrt->mantissa = cpu_to_le16(flow->mantissa);
		twt_agrt->req_type &=
			~cpu_to_le16(IEEE80211_TWT_REQTYPE_WAKE_INT_EXP);
		twt_agrt->req_type |= le16_encode_bits(
			flow->exp, IEEE80211_TWT_REQTYPE_WAKE_INT_EXP);

		break;
	case -1:
		DBG_STATE("TWT REJECT");
		ret_setup_cmd = TWT_SETUP_CMD_REJECT;
		break;
	default:
		DBG_STATE("TWT REJECT");
		ret_setup_cmd = TWT_SETUP_CMD_REJECT;
		break;
	}

out:
	twt_agrt->req_type &= ~cpu_to_le16(IEEE80211_TWT_REQTYPE_SETUP_CMD);
	twt_agrt->req_type |= le16_encode_bits(ret_setup_cmd,
					       IEEE80211_TWT_REQTYPE_SETUP_CMD);
}

static void nrc_mac_twt_teardown_request(struct ieee80211_hw *hw,
					 struct ieee80211_sta *sta, u8 flowid)
{
	struct nrc *nw = hw->priv;
	struct nrc_sta *i_sta = to_i_sta(sta);

	DBG_STATE("TWT Teardown from %pM (aid=%d flowid=%u)\n",
		  sta->addr, sta->aid, flowid);
	nrc_twt_sched_entry_del(nw, i_sta, flowid);
}

void nrc_mac_twt_sp_update(struct nrc *nw, struct ieee80211_sta *sta, int type)
{
	struct nrc_twt_sched *twt_sched = nw->twt_sched;
	struct nrc_sta *i_sta = to_i_sta(sta);
	struct nrc_twt_flow *flow;
	u8 flowid = 0;

	/* only one flow supported, I can't distinguish flow id with QoS NULL */
	if (NRC_MAX_STA_TWT_AGRT != 1)
		return;

	if (twt_sched == NULL)
		return;

	/* Use trylock to avoid blocking in atomic context (softirq) */
	if (!mutex_trylock(&twt_sched->mutex)) {
		/* If mutex is busy, skip this update to avoid scheduling while atomic */
		return;
	}

	if (!twt_sched->started) {
		goto unlock;
	}

	if (!(i_sta->twt.flowid_mask & BIT(flowid))) {
		goto unlock;
	}

	flow = &i_sta->twt.flow[flowid];

	if (type == 0) {
		nrc_twt_sched_start_update(twt_sched, i_sta, flow);
	} else {
		nrc_twt_sched_end_update(twt_sched, i_sta, flow);
	}

unlock:
	mutex_unlock(&twt_sched->mutex);
}

static ssize_t nrc_mac_twt_info_read(struct file *file, char __user *user_buf,
				     size_t count, loff_t *ppos)
{
	struct nrc *nw;
	struct nrc_twt_sched *twt_sched;

	char buf[128];
	char *text;
	int m, ret, text_size = 256;

	if (!file || !file->private_data) {
		ERR_WLAN("Invalid file pointer");
		return -EINVAL;
	}

	if (!ppos) {
		ERR_WLAN("Invalid ppos pointer");
		return -EINVAL;
	}

	if (!user_buf) {
		ERR_WLAN("Invalid user_buf pointer");
		return -EINVAL;
	}

	nw = file->private_data;
	twt_sched = nw->twt_sched;

	if (*ppos != 0) {
		return 0;
	}
	text = kmalloc(text_size, GFP_KERNEL);
	if (!text) {
		ERR_WLAN("Failed to allocate text buffer");
		return -ENOMEM;
	}

	m = 0;
	if (!twt_sched) {
		m += scnprintf(text + m, text_size - m, "TWT is disabled\n");
		goto done;
	}

	m += scnprintf(text + m, text_size - m, "Num:%u\n", twt_sched->num);
	nrc_get_time_str_from_usec(twt_sched->sp, buf, sizeof(buf));
	m += scnprintf(text + m, text_size - m, "Period:%llu usec (%s)\n",
		       twt_sched->sp, buf);
	nrc_get_time_str_from_usec(twt_sched->interval, buf, sizeof(buf));
	m += scnprintf(text + m, text_size - m, "Interval:%llu usec(%s)\n",
		       twt_sched->interval, buf);
	m += scnprintf(text + m, text_size - m, "Mantissa: %u\n",
		       twt_sched->mantissa);
	m += scnprintf(text + m, text_size - m, "Exponent: %u\n",
		       twt_sched->exponent);

done:
	m = min_t(int, m, text_size);

	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);
	kfree(text);

	return ret;
}

static ssize_t nrc_mac_twt_info_write(struct file *file, const char __user *buf,
				      size_t len, loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static ssize_t nrc_mac_twt_schedule_read(struct file *file,
					 char __user *user_buf, size_t count,
					 loff_t *ppos)
{
	struct nrc *nw = file->private_data;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;

	char *text;
	int m, ret, text_size = 256;
	u64 tsf;

	if (*ppos != 0) {
		return 0;
	}
	text = kmalloc(text_size, GFP_KERNEL);
	if (!text) {
		return -ENOMEM;
	}

	m = 0;
	if (!twt_sched) {
		m += scnprintf(text + m, text_size - m, "TWT is disabled\n");
		goto done;
	}

	mutex_lock(&twt_sched->mutex);

	if (twt_sched->started == false) {
		m += scnprintf(text + m, text_size - m, "TWT is not started\n");
		goto unlock;
	}

	/* Print the TSF only when the firmware returned a complete one */
	ret = nrc_wim_wlan_get_tsf(nw->vif[0], &tsf);
	if (ret)
		m += scnprintf(text + m, text_size - m,
			       "Current TSF: unavailable (%d)\n", ret);
	else
		m += scnprintf(text + m, text_size - m, "Current TSF: %llu\n",
			       tsf);

	m += scnprintf(text + m, text_size - m, "Count : %llu\n",
		       twt_sched->sched_count);

	m += scnprintf(text + m, text_size - m,
		       "Start TSF:%llu, Start Time:%lld\n",
		       twt_sched->start_tsf, twt_sched->start_time);

	m += scnprintf(text + m, text_size - m,
		       "Base TSF:%llu, Base Time:%lld\n", twt_sched->tsf,
		       twt_sched->time);

	m += scnprintf(text + m, text_size - m,
		       "Diff TSF:%lld, Diff Time:%lld\n", twt_sched->tsf_diff,
		       twt_sched->time_diff);

	m += scnprintf(text + m, text_size - m, "Diff Diff:%lld\n",
		       twt_sched->time_diff - twt_sched->tsf_diff);

unlock:
	mutex_unlock(&twt_sched->mutex);

done:
	m = min_t(int, m, text_size);

	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);
	kfree(text);

	return ret;
}

static ssize_t nrc_mac_twt_schedule_write(struct file *file,
					  const char __user *buf, size_t len,
					  loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static ssize_t nrc_mac_twt_dump_read(struct file *file, char __user *user_buf,
				     size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;

	char *text = NULL;
	int m, ret = 0;

	if (*ppos != 0) {
		return 0;
	}

	m = 0;
	if (!twt_sched) {
		goto done;
	}
	if (twt_sched->started == false) {
		goto done;
	}

	m = nrc_twt_sched_entry_dump(nw, &text);
	if (m < 0) {
		return 0;
	}

done:
	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);
	kfree(text);

	return ret;
}

static ssize_t nrc_mac_twt_dump_write(struct file *file, const char __user *buf,
				      size_t len, loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static ssize_t nrc_mac_twt_mon_read(struct file *file, char __user *user_buf,
				    size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;

	char *text = NULL;
	int m, ret = 0;

	if (*ppos != 0) {
		return 0;
	}

	m = 0;
	if (!twt_sched) {
		goto done;
	}
	if (twt_sched->started == false) {
		goto done;
	}

	m = nrc_twt_sched_entry_monitor(nw, &text);
	if (m < 0) {
		return 0;
	}

done:
	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);
	kfree(text);

	return ret;
}

static ssize_t nrc_mac_twt_mon_write(struct file *file, const char __user *buf,
				     size_t len, loff_t *ppos)
{
	DBG_STATE("%s:%d", __FUNCTION__, __LINE__);
	return len;
}

static ssize_t nrc_mac_twt_debug_read(struct file *file, char __user *user_buf,
				      size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;

	char *text = NULL;
	int m, ret = 0, text_size = 128;

	if (*ppos != 0) {
		return 0;
	}
	text = kmalloc(text_size, GFP_KERNEL);
	if (!text) {
		return -ENOMEM;
	}

	m = 0;
	if (!twt_sched) {
		m += scnprintf(text + m, text_size - m, "TWT is disabled\n");
		goto done;
	}

	m += scnprintf(text + m, text_size - m,
		       "Bit0: Dump TWT IE (%d)\n"
		       "Bit1: Dump TWT Time (%d)\n",
		       test_bit(TWT_DEBUG_IE_FLAG, &twt_sched->debug_flags),
		       test_bit(TWT_DEBUG_TIME_FLAG, &twt_sched->debug_flags));

done:
	m = min_t(int, m, text_size);
	ret = simple_read_from_buffer(user_buf, count, ppos, text, m);
	kfree(text);

	return ret;
}

static ssize_t nrc_mac_twt_debug_write(struct file *file,
				       const char __user *user_buf,
				       size_t count, loff_t *ppos)
{
	struct nrc *nw = file->private_data;
	struct nrc_twt_sched *twt_sched = nw->twt_sched;
	char buf[16];

	if (!twt_sched) {
		return -EINVAL;
	}

	if (count >= sizeof(buf))
		return -EINVAL;

	if (copy_from_user(buf, user_buf, count))
		return -EFAULT;

	if (count && buf[count - 1] == '\n')
		buf[count - 1] = '\0';
	else
		buf[count] = '\0';

	if (kstrtoul(buf, 0, &twt_sched->debug_flags))
		return -EINVAL;

	return count;
}

static const struct file_operations nrc_mac_twt_info_ops = {
	.read = nrc_mac_twt_info_read,
	.write = nrc_mac_twt_info_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static const struct file_operations nrc_mac_twt_schedule_ops = {
	.read = nrc_mac_twt_schedule_read,
	.write = nrc_mac_twt_schedule_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static const struct file_operations nrc_mac_twt_dump_ops = {
	.read = nrc_mac_twt_dump_read,
	.write = nrc_mac_twt_dump_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static const struct file_operations nrc_mac_twt_mon_ops = {
	.read = nrc_mac_twt_mon_read,
	.write = nrc_mac_twt_mon_write,
	.open = simple_open,
	.llseek = default_llseek,
};

static const struct file_operations nrc_mac_twt_debug_ops = {
	.read = nrc_mac_twt_debug_read,
	.write = nrc_mac_twt_debug_write,
	.open = simple_open,
	.llseek = default_llseek,
};

void nrc_mac_twt_debugfs_init(struct dentry *root,
			      void *nw) /* (struct nrc *nw) */
{
	debugfs_create_file("info", 0600, root, nw, &nrc_mac_twt_info_ops);
	debugfs_create_file("schedule", 0600, root, nw,
			    &nrc_mac_twt_schedule_ops);
	debugfs_create_file("dump", 0600, root, nw, &nrc_mac_twt_dump_ops);
	debugfs_create_file("monitor", 0600, root, nw, &nrc_mac_twt_mon_ops);
	debugfs_create_file("debug", 0600, root, nw, &nrc_mac_twt_debug_ops);
}
