// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2025 Newracom, Inc.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/netlink.h>
#include <linux/version.h>
#include <linux/mutex.h>
#include <net/sock.h>
#include <net/netlink.h>
#include <linux/skbuff.h>
#include <net/genetlink.h>
#include <linux/spi/spi.h>

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Local module headers */
#include "nrc-log.h"
#include "nrc-hif.h"
#include "mcp.h"

#include "nrc-hal-core-interface.h"
#include "nrc-mcp-transmit.h"
#include "nrc-mcp-init.h"
#include "nrc-netlink-driver.h"
#include "nrc-trx-stats.h"

/* Using common debug system - LOG_MODULE/LOG_LEVEL no longer needed */

struct user_info {
	uint32_t id;
	uint32_t portid;
	bool claimed; /* registered at least once since the module load */
};

static struct user_info user_info[CHAN_ID_MAX];

static const struct nla_policy nrc_policy[ATTR_MAX] = {
	[ATTR_REQUEST] = {.type = NLA_BINARY},
	[ATTR_RESPONSE] = {.type = NLA_BINARY},
};

static struct genl_family nrc_family[CHAN_ID_MAX];
static struct genl_ops nrc_ops[CHAN_ID_MAX][OPS_MAX];

#define DRIVER_CHAR_MAX (32)

typedef struct {
	char name[DRIVER_CHAR_MAX];
} __attribute__((packed)) driver_firmware_t;

typedef struct {
	char name[DRIVER_CHAR_MAX];
	char level[DRIVER_CHAR_MAX];
} __attribute__((packed)) driver_log_level_t;

typedef struct {
	uint16_t fw_tx_slot;
	uint16_t fw_rx_slot;
	uint16_t data;
} __attribute__((packed)) driver_credit_t;

int nrc_mcp_send_to_netlink(int id, struct sk_buff *skb, struct nrc_hif_device *hdev,
			    u8 hif_type, bool is_rx_path)
{
	struct sk_buff *reply_skb = NULL;
	void *reply_head = NULL;
	u32 portid;

	/* Validate input parameters */
	if (!skb || !skb->data) {
		ERR("Invalid SKB: skb=%p, data=%p", skb,
		    skb ? skb->data : NULL);
		return -EINVAL;
	}

	if (id < 0 || id >= CHAN_ID_MAX) {
		ERR("Invalid channel ID: %d (max: %d)", id,
		    CHAN_ID_MAX);
		goto cleanup;
	}

	/* Account F2H traffic (driver-local channels filtered inside) */
	if (is_rx_path)
		nrc_mcp_traffic_count_rx(id, skb->len);

	/* Check if netlink family is initialized */
	if (!nrc_family[id].name[0]) {
		ERR("Family %d not initialized", id);
		goto cleanup;
	}

	/* Check if user is connected. Read the port once: it can be
	 * released concurrently, and the check and the send must agree. */
	portid = READ_ONCE(user_info[id].portid);
	if (!portid) {
		/* A client that registered and then closed its socket counts
		 * as a failed delivery, as a send to its dead port used to:
		 * that is how an application that died shows up. A channel
		 * nobody ever registered on has no application, not a dead one.
		 * Debug only: it repeats on every event until a client comes. */
		if (READ_ONCE(user_info[id].claimed))
			nrc_trx_stats_nl_deliver(false);
		LOG_WIM("No user connected to channel %d", id);
		goto cleanup;
	}

	/* Size the message to the payload: a single ATTR_REQUEST attribute
	 * holding the whole frame. NLMSG_GOODSIZE is only ~3.7 KB on a 4 KB
	 * page, below the largest valid MCP RX frame the firmware may send
	 * (up to NRC_HIF_MAX_FRAME_LEN plus its header), which would then fail
	 * nla_put and be dropped. */
	reply_skb = genlmsg_new(nla_total_size(skb->len), GFP_KERNEL);
	if (!reply_skb) {
		ERR("Failed to allocate reply SKB");
		goto cleanup;
	}

	reply_head =
		genlmsg_put(reply_skb, 0, 0, &nrc_family[id], 0, ATTR_RESPONSE);
	if (!reply_head) {
		ERR("Failed to create message header");
		goto cleanup;
	}

	if (nla_put(reply_skb, ATTR_REQUEST, skb->len, skb->data)) {
		ERR("Failed to add TLV attribute");
		goto cleanup;
	}

	genlmsg_end(reply_skb, reply_head);

	LOG_WIM("Send to netlink: %s(%d), input_skb=%d, reply_skb=%d",
		nrc_mcp_channel_id_to_str(id), id, skb ? skb->len : 0,
		reply_skb ? reply_skb->len : 0);

	/* The delivery outcome is this driver's only window on the
	 * application's health: 0 means it is draining its socket, -ENOBUFS
	 * means it stopped reading (wedged). A client that is gone has had its
	 * port released and is counted as failed above, without a send.
	 * External health monitors read these counters back. */
	nrc_trx_stats_nl_deliver(genlmsg_unicast(&init_net, reply_skb,
						 portid) == 0);

	/* Track SKB free */
	NRC_SKB_TRACK_FREE(hdev, skb, hif_type, is_rx_path, false);

	return 0;

cleanup:
	if (reply_skb) {
		nlmsg_free(reply_skb);
	}
	if (skb) {
		/* Track SKB free */
		NRC_SKB_TRACK_FREE(hdev, skb, hif_type, is_rx_path, false);
	}

	return -ENOMEM;
}

/* Legacy in-app firmware ping interception.
 *
 * The customer app's HealthMonitor keeps sending TLV_TYPE_REQ_FIRMWARE_PING
 * over the control channel; its contract is simply "response = alive,
 * timeout = dead". When passive TRX evidence already answers the question,
 * the driver replies (or refuses) locally: in steady MCP operation no ping
 * ever reaches the chip, and a dead firmware no longer costs a 3s WIM wait
 * under the global genl mutex - it fails instantly.
 *
 *   0: forward every ping to the firmware (legacy behaviour)
 *   1: absorb when evidence exists; forward when there is none (default -
 *      the no-evidence case is an idle chip, unconfigured or with the MCP
 *      AP down or its beacon off, where a real round-trip is both harmless
 *      and the only honest answer)
 *   2: never forward; no evidence is treated as dead (strict no-ping mode,
 *      can misreport an idle-but-alive chip during bring-up, or while the
 *      MCP AP is down or its beacon off)
 */
static int intercept_fw_ping = 1;
module_param(intercept_fw_ping, int, 0644);
MODULE_PARM_DESC(intercept_fw_ping,
		 "Firmware ping interception (0=forward, 1=absorb+fallback, 2=absorb always)");

/* Evidence horizon: how recent the newest FW->host frame (or NEXT_GROUP
 * TBTT event) must be to count as proof of life. The bound to clear is one
 * beacon interval - the firmware owes a TBTT event every interval, and that
 * cadence turns out to survive everything an operator normally does: with
 * the heartbeat sampled at 100 ms, neither a same-band nor a cross-band CSA
 * (2.4G- and 5G-mapped non-S1G channels, 80-beacon countdown) nor a hostapd
 * restart ever gapped it by more than one interval (0.4 s at 300 TU),
 * because the MCP engine keeps its own beacon schedule in firmware.
 * The interval is configurable up to ~1.8 s, so 8 s is roughly 4x the worst
 * configurable cadence. Err generous: an intercepted ping that answers
 * -ETIMEDOUT inside a legitimate gap is counted as a real failure by the
 * customer's in-app HealthMonitor.
 */
static unsigned int fw_stall_ms = 8000;
module_param(fw_stall_ms, uint, 0644);
MODULE_PARM_DESC(fw_stall_ms, "TRX evidence age treated as a firmware stall (ms)");

enum nrc_fw_verdict {
	NRC_FW_VERDICT_ALIVE,
	NRC_FW_VERDICT_DEAD,
	NRC_FW_VERDICT_NO_EVIDENCE,
};

static enum nrc_fw_verdict nrc_mcp_fw_verdict(void)
{
	struct nrc_trx_stats_snap snap;

	nrc_trx_stats_snapshot(&snap);

	/* Once MCP beaconing has been seen, the firmware owes a NEXT_GROUP
	 * TBTT heartbeat every beacon interval, so that is the authoritative
	 * signal. hif_rx is deliberately NOT consulted here: the driver keeps
	 * re-queuing TX to a dead chip, and those retries bump hif_rx (the
	 * host interface still runs) even though the firmware is gone - trust
	 * it and a dead FW reads as alive. The NEVER sentinel (0xFFFFFFFF)
	 * can never pass the bound. */
	if (snap.mcp_active) {
		if (snap.mcp_event_age_ms < fw_stall_ms)
			return NRC_FW_VERDICT_ALIVE;
		return NRC_FW_VERDICT_DEAD;
	}

	/* Contract suspended (AP beacon off, or the MCP AP down): no heartbeat
	 * is owed, and hif_rx is the evidence refused above (a dead chip's
	 * retries bump it), so claim nothing - mode 1 then asks the firmware
	 * itself, and a dead one times out. */
	if (snap.mcp_suspended)
		return NRC_FW_VERDICT_NO_EVIDENCE;

	/* No MCP contract yet: there is no heartbeat to expect, so any fresh
	 * FW->host frame is the only life sign available. Absent even that,
	 * an idle unconfigured chip and a dead one are indistinguishable. */
	if (snap.hif_rx_age_ms < fw_stall_ms)
		return NRC_FW_VERDICT_ALIVE;
	return NRC_FW_VERDICT_NO_EVIDENCE;
}

/* Wire-identical substitute for the firmware's ping response: one TLV
 * 0x1025 with a single zero byte, delivered over CHAN_ID_CONTROL_F2H
 * exactly like the forwarded original (cf. umac_mcp_handle_firmware_ping).
 */
static int nrc_health_intercept_ping_reply(void)
{
	struct sk_buff *reply_skb = dev_alloc_skb(2048);
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct wim_tlv *reply_tlv;
	u8 *ping_data;

	if (!reply_skb) {
		LOG_ERR("Failed to allocate intercepted ping response SKB");
		return -ENOMEM;
	}

	NRC_SKB_TRACK_ALLOC(hdev, reply_skb, HIF_TYPE_ND_WIM, false, false);

	reply_tlv = (void *)reply_skb->data;
	reply_tlv->t = TLV_TYPE_RSP_FIRMWARE_PING;
	reply_tlv->l = sizeof(u8);
	ping_data = (void *)reply_tlv->v;
	*ping_data = 0;

	skb_put(reply_skb, reply_tlv->l + sizeof(*reply_tlv));

	return nrc_mcp_send_to_netlink(CHAN_ID_CONTROL_F2H, reply_skb, hdev,
			       HIF_TYPE_ND_WIM, false);
}

/* The TLV a request attribute carries, or NULL when its framing does not
 * fit: the attribute must hold the TLV header, and the value length the
 * header claims must not run past the attribute. Everything a handler reads
 * or copies from the TLV is then inside the request.
 */
static struct wim_tlv *nrc_nl_request_tlv(const struct nlattr *attr,
					  const char *who)
{
	struct wim_tlv *tlv;

	if (nla_len(attr) < (int)sizeof(*tlv)) {
		LOG_ERR("%s: Short request (%d bytes)", who, nla_len(attr));
		return NULL;
	}

	tlv = nla_data(attr);

	if ((int)(sizeof(*tlv) + tlv->l) > nla_len(attr)) {
		LOG_ERR("%s: TLV length %u exceeds attribute size %d", who,
			tlv->l, nla_len(attr));
		return NULL;
	}

	return tlv;
}

static int process_control_h2f(struct sk_buff *skb, struct genl_info *info)
{
	int ret;
	struct nlattr *attr = info->attrs[ATTR_REQUEST];
	struct wim_tlv *tlv;

	nrc_trx_stats_nl_cmd();

	if (!attr) {
		ERR("Missing DRIVER_ATTR_TLV attribute");
		return -EINVAL;
	}

	if (nla_len(attr) < (int)sizeof(struct wim_tlv)) {
		ERR("TLV attribute too short (%d)", nla_len(attr));
		return -EINVAL;
	}

	/* The WIM request copies tlv->l bytes out of the attribute, so the
	 * TLV header and the length it claims must both lie inside it. */
	tlv = nrc_nl_request_tlv(attr, __func__);
	if (!tlv)
		return -EINVAL;

	if (intercept_fw_ping && tlv->t == TLV_TYPE_REQ_FIRMWARE_PING) {
		switch (nrc_mcp_fw_verdict()) {
		case NRC_FW_VERDICT_ALIVE:
			return nrc_health_intercept_ping_reply();
		case NRC_FW_VERDICT_DEAD:
			/* Same outcome the app sees today (its recv times
			 * out), minus the 3s WIM wait under the genl mutex. */
			return -ETIMEDOUT;
		case NRC_FW_VERDICT_NO_EVIDENCE:
			if (intercept_fw_ping >= 2)
				return -ETIMEDOUT;
			break; /* mode 1: the one case a real ping remains */
		}
	}

	/* Bound the embedded TLV length against the actual attribute payload */
	if (tlv->l > nla_len(attr) - (int)sizeof(struct wim_tlv)) {
		ERR("TLV payload length %u exceeds attribute", tlv->l);
		return -EINVAL;
	}

	/* Process WIM TLVs specific to MCP control channel */
	ret = nrc_mcp_process_wim_request_wait(CHAN_ID_CONTROL_H2F,
					       CHAN_ID_CONTROL_F2H,
					       WIM_CMD_MCP_CHAN_ID_CONTROL_H2F,
					       tlv);
	if (ret) {
		ERR("Failed to WIM tlv->type=0x%x err %d", tlv->t, ret);
	}

	/* While the application has the MCP AP down the firmware sends no
	 * beacon and no NEXT_GROUP, so the liveness verdict must not read that
	 * silence as a dead firmware. Suspend the heartbeat contract only once
	 * the firmware has confirmed the AP down - an unanswered request stops
	 * nothing, and a firmware that failed to answer is the one the verdict
	 * must still catch. Resume it on any request that configures the AP
	 * again and reached the firmware, answered or not: a heartbeat is owed
	 * from then on. -ENOMEM and -EMSGSIZE (a request longer than the
	 * firmware takes) mean the request never left the host, so the AP is
	 * still down and the app's retry is the one that resumes it. */
	if (tlv->t == TLV_TYPE_REQ_CONFIG_AP_DOWN && !ret)
		nrc_trx_stats_mcp_ap(false);
	else if ((tlv->t == TLV_TYPE_REQ_CONFIG_AP ||
		  tlv->t == TLV_TYPE_REQ_CONFIG_AP_UP) &&
		 ret != -ENOMEM && ret != -EMSGSIZE)
		nrc_trx_stats_mcp_ap(true);

	return ret;
}

static int process_control_f2h(struct sk_buff *skb, struct genl_info *info)
{
	/* not allowed */
	return 0;
}

static int process_data(struct sk_buff *skb, struct genl_info *info)
{
	int ret;
	struct nlattr *attr = info->attrs[ATTR_REQUEST];

	nrc_trx_stats_nl_cmd();

	if (!attr) {
		ERR("Missing DRIVER_ATTR_TLV attribute");
		return -EINVAL;
	}

	if (nla_len(attr) <= 0) {
		ERR("Empty data payload");
		return -EINVAL;
	}

	DBG_TX("MCP: Processing data H2F len=%u", nla_len(attr));

	/* Transmit as HIF_TYPE_FRAME with HIF_FRAME_SUB_MCP_DATA */
	ret = nrc_mcp_xmit_hif_frame(HIF_FRAME_SUB_MCP_DATA,
				     (u8 *)nla_data(attr), nla_len(attr),
				     false);
	if (ret) {
		ERR("Failed to transmit protocol frame, err=%d", ret);
		return ret;
	}

	return 0;
}

static int process_event(struct sk_buff *skb, struct genl_info *info)
{
	/* not allowed */
	return 0;
}

static int process_protocol_h2f(struct sk_buff *skb, struct genl_info *info)
{
	int ret;
	struct nlattr *attr = info->attrs[ATTR_REQUEST];

	nrc_trx_stats_nl_cmd();

	if (!attr) {
		ERR("Missing DRIVER_ATTR_TLV attribute");
		return -EINVAL;
	}

	if (nla_len(attr) <= 0) {
		ERR("Empty protocol payload");
		return -EINVAL;
	}

	DBG_TX("MCP: Processing protocol H2F len=%u", nla_len(attr));

	/* Transmit as HIF_TYPE_FRAME with HIF_FRAME_SUB_MCP_PROTOCOL */
	ret = nrc_mcp_xmit_hif_frame(HIF_FRAME_SUB_MCP_PROTOCOL,
				     (u8 *)nla_data(attr), nla_len(attr),
				     false);
	if (ret) {
		ERR("Failed to transmit protocol frame, err=%d", ret);
		return ret;
	}

	return 0;
}

static int process_protocol_f2h(struct sk_buff *skb, struct genl_info *info)
{
	/* not allowed */
	return 0;
}

static int process_protocol_event(struct sk_buff *skb, struct genl_info *info)
{
	/* not allowed */
	return 0;
}

static int process_driver_h2d(struct sk_buff *skb, struct genl_info *info)
{
	struct nlattr *attr = info->attrs[ATTR_REQUEST];
	struct wim_tlv *tlv;
	int ret;

	if (!attr) {
		ERR("Missing DRIVER_ATTR_TLV attribute");
		return -EINVAL;
	}

	if (nla_len(attr) < (int)sizeof(struct wim_tlv)) {
		ERR("TLV attribute too short (%d)", nla_len(attr));
		return -EINVAL;
	}

	tlv = nrc_nl_request_tlv(attr, __func__);
	if (!tlv)
		return -EINVAL;

	if (tlv->t == TLV_TYPE_DRIVER_RAW_PACKET) {
		/* Raw packet with pre-built HIF header - send directly without modification */
		driver_raw_packet_t *raw_pkt = (driver_raw_packet_t *)(tlv + 1);
		struct hif *hif = (struct hif *)raw_pkt->data;

		/* The packet's own length field must stay inside the TLV:
		 * that many bytes are copied into the frame sent to the chip. */
		if (tlv->l < sizeof(*raw_pkt) ||
		    raw_pkt->length > tlv->l - sizeof(*raw_pkt)) {
			LOG_ERR("%s: Raw packet does not fit its TLV (%u bytes)",
				__func__, tlv->l);
			return -EINVAL;
		}

		/* The packet goes out as it is, so it must start with a whole
		 * HIF header whose len (payload only, header excluded, as the
		 * driver itself fills it) matches what follows: the HAL reads
		 * the header from the frame, and the chip sizes the transfer
		 * by it while the host sends the frame's real length.
		 * It rides the MCP queue, so it must also be an MCP frame: the
		 * HAL takes any other FRAME subtype for a mac80211 frame (AC
		 * credit accounting, then a TX status on an skb mac80211 never
		 * saw), and any other type would hand the chip a WIM command
		 * or worse straight from user space. */
		if (raw_pkt->length < sizeof(struct hif) ||
		    hif->len != raw_pkt->length - sizeof(struct hif) ||
		    hif->type != HIF_TYPE_FRAME ||
		    (hif->subtype != HIF_FRAME_SUB_MCP_DATA &&
		     hif->subtype != HIF_FRAME_SUB_MCP_PROTOCOL)) {
			LOG_ERR("%s: Raw packet is not a valid MCP HIF frame (%u bytes)",
				__func__, raw_pkt->length);
			return -EINVAL;
		}

		/* The rest of the header must be self-consistent too, or the
		 * frame goes out carrying a lie about itself. The checksum in
		 * flags has to match type and len (the firmware drops an MCP
		 * frame whose checksum is wrong, after the host has spent slots
		 * on it), and vifindex must be 0: a raw frame rides the single
		 * MCP interface, and a bogus index would steer per-VIF handling
		 * on the chip. */
		if (hif->flags != HIF_HEADER_CALC_CHECKSUM(hif->type, hif->len) ||
		    hif->vifindex != 0) {
			LOG_ERR("%s: Raw packet header is inconsistent (flags=0x%02x vif=%d)",
				__func__, hif->flags, hif->vifindex);
			return -EINVAL;
		}

		DBG_TX("Raw packet TX: length=%d", raw_pkt->length);

		/* Transmit raw packet with HIF header already included */
		ret = nrc_mcp_xmit_hif_frame(hif->subtype,
					     raw_pkt->data, raw_pkt->length,
					     true);
		if (ret) {
			ERR("Failed to transmit protocol frame, err=%d", ret);
			return ret;
		}
	} else if (tlv->t == TLV_TYPE_DRIVER_FIRMWARE) {
		driver_firmware_t *firmware = (driver_firmware_t *)(tlv + 1);

		if (tlv->l < sizeof(*firmware)) {
			LOG_ERR("%s: Short firmware request (%u bytes)",
				__func__, tlv->l);
			return -EINVAL;
		}

		/* The name is a fixed-size field the sender may fill to the
		 * last byte, so print it bounded rather than to a NUL. */
		LOG_INFO("MCP: Firmware download request skipped: %.*s",
			 DRIVER_CHAR_MAX, firmware->name);

		/* Trigger network restart which will handle firmware download */
		// nrc_hal_ops_nw_restart();
	} else if (tlv->t == TLV_TYPE_DRIVER_SET_LOG) {
		driver_log_level_t *log = (driver_log_level_t *)(tlv + 1);
		char name[DRIVER_CHAR_MAX + 1];
		char level[DRIVER_CHAR_MAX + 1];

		if (tlv->l < sizeof(*log)) {
			LOG_ERR("%s: Short SET_LOG request (%u bytes)", __func__,
				tlv->l);
			return -EINVAL;
		}

		/* Fixed-size fields with no terminator guaranteed: take
		 * terminated copies before treating them as strings. */
		memcpy(name, log->name, DRIVER_CHAR_MAX);
		name[DRIVER_CHAR_MAX] = '\0';
		memcpy(level, log->level, DRIVER_CHAR_MAX);
		level[DRIVER_CHAR_MAX] = '\0';

		LOG_INFO("MCP: SET_LOG name=%s level=%s", name, level);
		nrc_logger_set(name, level);
	} else if (tlv->t == TLV_TYPE_DRIVER_REQ_CREDIT) {
		struct sk_buff *reply_skb = dev_alloc_skb(2048);
		driver_credit_t *credit;
		struct mcp_priv *mcp = nrc_mcp_get_device();
		struct nrc_hif_device *hdev = mcp ? mcp->hdev : NULL;
		struct wim_tlv *tlv;

		if (!reply_skb) {
			ERR("Failed to allocate credit response SKB");
			return -ENOMEM;
		}

		/* Track internal SKB allocation (TX path) */
		NRC_SKB_TRACK_ALLOC(hdev, reply_skb, HIF_TYPE_ND_WIM, false,
				    false);

		tlv = (void *)reply_skb->data;
		tlv->t = TLV_TYPE_DRIVER_RSP_CREDIT;
		tlv->l = sizeof(driver_credit_t);
		credit = (void *)tlv->v;
		if (hdev) {
			credit->fw_tx_slot = hdev->slot[TX_SLOT].count;
			credit->fw_rx_slot = hdev->slot[RX_SLOT].count;
			credit->data = 0;
		} else {
			credit->fw_tx_slot = 0;
			credit->fw_rx_slot = 0;
			credit->data = 0;
		}

		skb_put(reply_skb, tlv->l + sizeof(*tlv));

		LOG_WIM("tx_slot=%d, rx_slot=%d, data=%d", credit->fw_tx_slot,
			credit->fw_rx_slot, credit->data);

		/* nrc_mcp_send_to_netlink will free the SKB */
		nrc_mcp_send_to_netlink(CHAN_ID_DRIVER_D2H, reply_skb, hdev,
					HIF_TYPE_ND_WIM, false);
	} else if (tlv->t == TLV_TYPE_REQ_DRIVER_PING) {
		struct sk_buff *reply_skb = dev_alloc_skb(2048);
		struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
		u8 *ping_data;
		struct wim_tlv *reply_tlv;

		if (!reply_skb) {
			ERR("Failed to allocate driver ping response SKB");
			return -ENOMEM;
		}

		/* Track internal SKB allocation (TX path) */
		NRC_SKB_TRACK_ALLOC(hdev, reply_skb, HIF_TYPE_ND_WIM, false,
				    false);

		reply_tlv = (void *)reply_skb->data;
		reply_tlv->t = TLV_TYPE_RSP_DRIVER_PING;
		reply_tlv->l = sizeof(u8);
		ping_data = (void *)reply_tlv->v;
		*ping_data = 0; // Dummy response

		skb_put(reply_skb, reply_tlv->l + sizeof(*reply_tlv));

		DBG_WIM("Driver ping: Request received and response sent");

		nrc_mcp_send_to_netlink(CHAN_ID_DRIVER_D2H, reply_skb, hdev,
					HIF_TYPE_ND_WIM, false);
	} else {
		ERR("Unknown: tlv->type=0x%x tlv->length=%d", tlv->t, tlv->l);
	}

	return 0;
}

static int process_driver_d2h(struct sk_buff *skb, struct genl_info *info)
{
	/* not allowed */
	return 0;
}

/* ========================================================================
 * Health Channel (CHAN_ID_HEALTH)
 *
 * Stateless request/response: replies are delivered with genlmsg_reply()
 * to the requester's portid/seq, so no OPS_INIT registration is needed
 * and an external monitor cannot steal responses of the other channels.
 * Multiple concurrent clients are safe. Runtime failures are reported
 * in-band via health_ping_rsp_t.status; negative doit returns are
 * reserved for malformed requests.
 * ======================================================================== */

static int nrc_health_reply(struct genl_info *info, const void *data, u16 len)
{
	struct sk_buff *msg;
	void *hdr;

	msg = genlmsg_new(NLMSG_GOODSIZE, GFP_KERNEL);
	if (!msg) {
		LOG_ERR("Health: failed to allocate reply message");
		return -ENOMEM;
	}

	/* Echo the requester's portid/seq so libnl sequence checks pass.
	 * Payload encoding matches nrc_mcp_send_to_netlink(): genl cmd is
	 * ATTR_RESPONSE, TLV blob in attribute ATTR_REQUEST.
	 */
	hdr = genlmsg_put(msg, info->snd_portid, info->snd_seq,
			  &nrc_family[CHAN_ID_HEALTH], 0, ATTR_RESPONSE);
	if (!hdr || nla_put(msg, ATTR_REQUEST, len, data)) {
		LOG_ERR("Health: failed to build reply message");
		nlmsg_free(msg);
		return -EMSGSIZE;
	}

	genlmsg_end(msg, hdr);

	return genlmsg_reply(msg, info); /* consumes msg */
}

static void nrc_health_fill_state(health_ping_rsp_t *rsp, u8 status)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	memset(rsp, 0, sizeof(*rsp));
	rsp->status = status;

	if (!hdev) {
		rsp->drv_state = NRC_HEALTH_FIELD_UNKNOWN;
		rsp->ps_state = NRC_HEALTH_FIELD_UNKNOWN;
		rsp->ps_mode = NRC_HEALTH_FIELD_UNKNOWN;
		return;
	}

	rsp->drv_state = (u8)NRC_HIF_DRV_STATE(hdev);
	rsp->ps_state = (u8)nrc_ps_get_state(&hdev->ps);
	rsp->ps_mode = (u8)hdev->ps.mode;
	rsp->fw_tx_slot = hdev->slot[TX_SLOT].count;
	rsp->fw_rx_slot = hdev->slot[RX_SLOT].count;
}

static int process_health_driver_ping(struct genl_info *info)
{
	u8 buf[sizeof(struct wim_tlv) + sizeof(health_ping_rsp_t)];
	struct wim_tlv *tlv = (struct wim_tlv *)buf;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	u8 status = NRC_HEALTH_OK;

	if (!hdev || !hdev->started) {
		status = NRC_HEALTH_DRV_NOT_READY;
	}

	tlv->t = TLV_TYPE_RSP_DRIVER_PING;
	tlv->l = sizeof(health_ping_rsp_t);
	nrc_health_fill_state((health_ping_rsp_t *)tlv->v, status);

	DBG_WIM("Health: driver ping (status=%u)", status);

	return nrc_health_reply(info, buf, sizeof(buf));
}

/* TRX counter snapshot: everything the monitor needs to judge firmware
 * aliveness without a chip round-trip. Local memory reads only - never
 * blocks, never touches the shared WIM slot.
 */
static int process_health_trx_stats(struct genl_info *info)
{
	u8 buf[sizeof(struct wim_tlv) + sizeof(health_trx_stats_rsp_t)];
	struct wim_tlv *tlv = (struct wim_tlv *)buf;
	health_trx_stats_rsp_t *rsp = (health_trx_stats_rsp_t *)tlv->v;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_trx_stats_snap snap;

	nrc_trx_stats_snapshot(&snap);

	/* Clear through buf, not rsp: rsp points into the zero-length
	 * wim_tlv::v[], which FORTIFY_SOURCE treats as a 0-byte field under
	 * -fstrict-flex-arrays=3 (kernel 6.5+) and rejects the memset.
	 */
	memset(buf, 0, sizeof(buf));
	tlv->t = TLV_TYPE_RSP_TRX_STATS;
	tlv->l = sizeof(*rsp);

	rsp->status = (hdev && hdev->started) ? NRC_HEALTH_OK :
						NRC_HEALTH_DRV_NOT_READY;
	rsp->drv_state = hdev ? (u8)NRC_HIF_DRV_STATE(hdev) :
				NRC_HEALTH_FIELD_UNKNOWN;
	rsp->ps_state = hdev ? (u8)nrc_ps_get_state(&hdev->ps) :
			       NRC_HEALTH_FIELD_UNKNOWN;
	rsp->mcp_active = snap.mcp_active ? 1 : 0;
	rsp->hif_rx_age_ms = snap.hif_rx_age_ms;
	rsp->mcp_event_age_ms = snap.mcp_event_age_ms;
	rsp->hif_rx = snap.hif_rx;
	rsp->hif_tx = snap.hif_tx;
	rsp->wlan_rx = snap.wlan_rx;
	rsp->wlan_tx = snap.wlan_tx;
	rsp->mcp_rx = snap.mcp_rx;
	rsp->mcp_tx = snap.mcp_tx;
	rsp->mcp_event = snap.mcp_event;
	rsp->nl_tx_ok = snap.nl_tx_ok;
	rsp->nl_tx_fail = snap.nl_tx_fail;
	rsp->nl_rx_cmd = snap.nl_rx_cmd;
	rsp->nl_tx_ok_age_ms = snap.nl_tx_ok_age_ms;
	rsp->nl_tx_fail_age_ms = snap.nl_tx_fail_age_ms;
	rsp->nl_rx_cmd_age_ms = snap.nl_rx_cmd_age_ms;
	rsp->nl_connected = snap.nl_connected ? 1 : 0;
	rsp->fw_wdt = (u32)snap.fw_wdt;

	return nrc_health_reply(info, buf, sizeof(buf));
}

static int process_health(struct sk_buff *skb, struct genl_info *info)
{
	struct nlattr *attr = info->attrs[ATTR_REQUEST];
	struct wim_tlv *tlv;

	if (!attr) {
		LOG_ERR("%s: Missing ATTR_REQUEST attribute", __func__);
		return -EINVAL;
	}

	/* This channel is exposed to arbitrary external processes, so
	 * validate the TLV framing before touching it.
	 */
	tlv = nrc_nl_request_tlv(attr, __func__);
	if (!tlv)
		return -EINVAL;

	switch (tlv->t) {
	case TLV_TYPE_REQ_DRIVER_PING:
		return process_health_driver_ping(info);
	case TLV_TYPE_REQ_TRX_STATS:
		return process_health_trx_stats(info);
	default:
		/* Includes TLV_TYPE_REQ_FIRMWARE_PING: this channel judges
		 * the firmware from TRX evidence and never pings it. */
		LOG_ERR("%s: Unsupported tlv->type=0x%x", __func__, tlv->t);
		return -EOPNOTSUPP;
	}
}

/*
 * Each channel delivers to the one socket that registered on it. A socket
 * may register again; another one is refused while it lives, and the slot
 * is freed when it closes (nrc_nl_release()). Registration runs under
 * genl_mutex but release does not, so the slot only changes by cmpxchg.
 *
 * netlink_release() frees the port before it sends NETLINK_URELEASE. A new
 * socket that binds that port in between and registers is taken for the
 * owner registering again, then loses the slot to the notification. libnl
 * hands a port back only after close() has returned, so this is not
 * expected in practice.
 */
static int nrc_nl_claim(int id, struct genl_info *info)
{
	u32 cur = cmpxchg(&user_info[id].portid, 0, info->snd_portid);

	if (cur && cur != info->snd_portid)
		return -EBUSY;

	WRITE_ONCE(user_info[id].claimed, true);
	nrc_trx_stats_nl_connected();
	return 0;
}

static int nrc_nl_release(struct notifier_block *nb, unsigned long state,
			  void *data)
{
	struct netlink_notify *n = data;
	int id;

	/* The families live in init_net only (netnsok is false). */
	if (state != NETLINK_URELEASE || n->protocol != NETLINK_GENERIC ||
	    !net_eq(n->net, &init_net))
		return NOTIFY_DONE;

	for (id = 0; id < CHAN_ID_MAX; id++)
		cmpxchg(&user_info[id].portid, n->portid, 0);

	return NOTIFY_DONE;
}

static struct notifier_block nrc_nl_notifier = {
	.notifier_call = nrc_nl_release,
};

static int process_health_init(struct sk_buff *skb, struct genl_info *info)
{
	/* Deliberate no-op: the health channel is stateless and never
	 * registers a portid in user_info[], so it cannot hijack the
	 * response delivery of the other channels.
	 */
	return 0;
}

static int process_control_h2f_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_CONTROL_H2F, info);
}

static int process_control_f2h_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_CONTROL_F2H, info);
}

static int process_data_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_DATA, info);
}

static int process_event_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_EVENT, info);
}

static int process_protocol_h2f_init(struct sk_buff *skb,
				     struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_PROTOCOL_H2F, info);
}

static int process_protocol_f2h_init(struct sk_buff *skb,
				     struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_PROTOCOL_F2H, info);
}

static int process_protocol_event_init(struct sk_buff *skb,
				       struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_PROTOCOL_EVENT, info);
}

static int process_driver_d2h_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_DRIVER_D2H, info);
}

static int process_driver_h2d_init(struct sk_buff *skb, struct genl_info *info)
{
	return nrc_nl_claim(CHAN_ID_DRIVER_H2D, info);
}

static int init_family(int id)
{
	struct genl_family *family = &nrc_family[id];
	struct genl_ops *ops = nrc_ops[id];
	struct user_info *info = &user_info[id];
	size_t n_ops = OPS_MAX;

	/* Initialize the family structure to zero */
	memset(family, 0, sizeof(*family));
	memset(ops, 0, sizeof(nrc_ops[id]));

	family->version = ATTR_VERSION;
	/* ATTR_MAX counts the attributes (the highest is ATTR_RESPONSE), and
	 * maxattr is the highest one the policy table covers: genetlink
	 * indexes nrc_policy[] up to maxattr. */
	family->maxattr = ATTR_MAX - 1;
	family->module = THIS_MODULE;
	family->ops = ops;
	family->n_ops = n_ops;
	//family->priv = info;

	/*
	 * Every channel of this private family is a device-control surface and
	 * requires CAP_NET_ADMIN. The host->device channels submit raw frames
	 * to the firmware, and the device->host channels register the portid
	 * that later receives the unicast traffic: the registration is a single
	 * last-writer-wins slot per channel, so an ungated init would let any
	 * local process take over an already-registered delivery channel.
	 */
	ops[OPS_INIT].cmd = OPS_INIT;
	ops[OPS_INIT].flags = GENL_ADMIN_PERM;
	ops[OPS_INIT].policy = nrc_policy;

	ops[OPS_REQUEST].cmd = OPS_REQUEST;
	ops[OPS_REQUEST].flags = GENL_ADMIN_PERM;
	ops[OPS_REQUEST].policy = nrc_policy;

#if KERNEL_VERSION(6, 2, 0) <= LINUX_VERSION_CODE
/* Kernel 6.2+ has validate field and resv_start_op */
#if KERNEL_VERSION(6, 6, 0) <= LINUX_VERSION_CODE
	if (ops[OPS_INIT].cmd >= family->resv_start_op) {
		ops[OPS_INIT].validate = 0;
		ops[OPS_REQUEST].validate = 0;
	} else {
		ops[OPS_INIT].validate = GENL_DONT_VALIDATE_STRICT |
					 GENL_DONT_VALIDATE_DUMP;
		ops[OPS_REQUEST].validate = GENL_DONT_VALIDATE_STRICT |
					    GENL_DONT_VALIDATE_DUMP;
	}
#else
	ops[OPS_INIT].validate = GENL_DONT_VALIDATE_STRICT |
				 GENL_DONT_VALIDATE_DUMP;
	ops[OPS_REQUEST].validate = GENL_DONT_VALIDATE_STRICT |
				    GENL_DONT_VALIDATE_DUMP;
#endif
#else
	/* Kernel 6.1 and earlier don't have validate field */
#endif

	info->id = id;

	switch (id) {
	case CHAN_ID_CONTROL_H2F:
		strcpy(family->name, "nrc-ctrl-h2f");
		ops[OPS_INIT].doit = process_control_h2f_init;
		ops[OPS_REQUEST].doit = process_control_h2f;
		break;

	case CHAN_ID_CONTROL_F2H:
		strcpy(family->name, "nrc-ctrl-f2h");
		ops[OPS_INIT].doit = process_control_f2h_init;
		ops[OPS_REQUEST].doit = process_control_f2h;
		break;

	case CHAN_ID_DATA:
		strcpy(family->name, "nrc-data");
		ops[OPS_INIT].doit = process_data_init;
		ops[OPS_REQUEST].doit = process_data;
		break;

	case CHAN_ID_EVENT:
		strcpy(family->name, "nrc-event");
		ops[OPS_INIT].doit = process_event_init;
		ops[OPS_REQUEST].doit = process_event;
		break;

	case CHAN_ID_PROTOCOL_H2F:
		strcpy(family->name, "nrc-proto-h2f");
		ops[OPS_INIT].doit = process_protocol_h2f_init;
		ops[OPS_REQUEST].doit = process_protocol_h2f;
		break;

	case CHAN_ID_PROTOCOL_F2H:
		strcpy(family->name, "nrc-proto-f2h");
		ops[OPS_INIT].doit = process_protocol_f2h_init;
		ops[OPS_REQUEST].doit = process_protocol_f2h;
		break;

	case CHAN_ID_PROTOCOL_EVENT:
		strcpy(family->name, "nrc-proto-event");
		ops[OPS_INIT].doit = process_protocol_event_init;
		ops[OPS_REQUEST].doit = process_protocol_event;
		break;

	case CHAN_ID_DRIVER_H2D:
		strcpy(family->name, "nrc-driver-h2d");
		ops[OPS_INIT].doit = process_driver_h2d_init;
		ops[OPS_REQUEST].doit = process_driver_h2d;
		break;

	case CHAN_ID_DRIVER_D2H:
		strcpy(family->name, "nrc-driver-d2h");
		ops[OPS_INIT].doit = process_driver_d2h_init;
		ops[OPS_REQUEST].doit = process_driver_d2h;
		break;

	case CHAN_ID_HEALTH:
		strcpy(family->name, "nrc-health");
		ops[OPS_INIT].doit = process_health_init;
		ops[OPS_REQUEST].doit = process_health;
		break;
	}
	return genl_register_family(family);
}

static void deinit_family(struct genl_family *family)
{
	genl_unregister_family(family);
}

int nrc_mcp_netlink_driver_init(struct nrc_hif_device *hdev)
{
	int ret;
	int id, deinit_id;

	LOG_INFO("MCP: %s", __FUNCTION__);

	/* Before the families: no registration may outlive its socket. */
	ret = netlink_register_notifier(&nrc_nl_notifier);
	if (ret) {
		ERR("Failed to register netlink notifier: %d", ret);
		return ret;
	}

	for (id = 0; id < CHAN_ID_MAX; id++) {
		ret = init_family(id);
		if (ret) {
			ERR("Failed to register family[%d]: %d", id, ret);
			goto err;
		}
	}

	return 0;

err:
	for (deinit_id = 0; deinit_id < id; deinit_id++) {
		deinit_family(&nrc_family[deinit_id]);
	}
	netlink_unregister_notifier(&nrc_nl_notifier);
	return -EINVAL;
}

void nrc_mcp_netlink_driver_exit(void)
{
	int id;

	LOG_INFO("MCP: %s", __FUNCTION__);

	for (id = 0; id < CHAN_ID_MAX; id++) {
		deinit_family(&nrc_family[id]);
	}
	netlink_unregister_notifier(&nrc_nl_notifier);
}
