// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * NRC MCP Transmit Implementation
 * Provides transmission functions for MCP WIM and HIF frames
 *
 * Copyright (c) 2016-2025 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/netlink.h>
#include <linux/skbuff.h>
#include <net/genetlink.h>
#include <linux/ieee80211.h>

/* Common headers */
#include "nrc-wim-types.h"
#include "nrc-debug-common.h"
#include "nrc-hal-core-interface.h"
#include "nrc-hif.h"

/* Local headers */
#include "nrc-log.h"
#include "nrc-netlink-driver.h"
#include "nrc-mcp-transmit.h"
#include "nrc-mcp-init.h"
#include "nrc-debug.h"
#include "mcp.h"
#include "nrc-trx-stats.h"

const char *nrc_mcp_channel_id_to_str(int channel)
{
	static const char *table[CHAN_ID_MAX + 1] = {
		"CHAN_ID_CONTROL_H2F",	  "CHAN_ID_CONTROL_F2H",
		"CHAN_ID_DATA",		  "CHAN_ID_EVENT",
		"CHAN_ID_PROTOCOL_H2F",	  "CHAN_ID_PROTOCOL_F2H",
		"CHAN_ID_PROTOCOL_EVENT", "CHAN_ID_DRIVER_H2D",
		"CHAN_ID_DRIVER_D2H",	  "CHAN_ID_HEALTH",
		"CHAN_ID_UNDEFINED"};

	if (channel < CHAN_ID_CONTROL_H2F || channel >= CHAN_ID_MAX) {
		return table[CHAN_ID_MAX];
	}

	return table[channel];
}

/**
 * nrc_mcp_wim_request_wait_resp - Send TLV as MCP WIM request, return response
 * @cmd: WIM command code (e.g. WIM_CMD_MCP_CHAN_ID_CONTROL_H2F)
 * @tlv: TLV structure containing the WIM command payload
 * @resp_out: on success (return 0), response SKB with the wim_hdr already
 *            stripped (skb->data points at the response TLV blob). The
 *            caller owns the SKB and must free it with
 *            NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, true, false).
 *
 * Same WIM round-trip as nrc_mcp_process_wim_request_wait(), but hands the
 * response back to the caller instead of forwarding it to a netlink channel,
 * and propagates the real HAL error code instead of collapsing to timeout.
 *
 * Return: 0 on success, -ENOMEM on allocation failure, -EMSGSIZE when the
 *         WIM header plus TLV exceed NRC_HIF_MAX_FRAME_LEN, or the
 *         nrc_hal_ops_wim_send_sync() error (-ETIMEDOUT, -EIO, ...) with
 *         *resp_out set to NULL
 */
static int nrc_mcp_wim_request_wait_resp(int cmd, struct wim_tlv *tlv,
					 struct sk_buff **resp_out)
{
	struct sk_buff *wim_resp = NULL;
	struct sk_buff *wim_skb;
	u32 wim_len;
	int ret;

	*resp_out = NULL;

	/* The WIM header and the TLV are the HIF payload, which the firmware
	 * accepts up to NRC_HIF_MAX_FRAME_LEN (hal/nrc7394/hal_cspi.c rejects
	 * a longer one, as nrc_mcp_xmit_hif_frame() notes). The TLV length
	 * comes from the application, so refuse an oversized request here,
	 * before allocating for it; it never reaches the firmware, which the
	 * caller tells apart by -EMSGSIZE. */
	if (sizeof(struct wim) + tlv_len(tlv->l) > NRC_HIF_MAX_FRAME_LEN) {
		LOG_ERR("MCP: WIM request too long for HIF TX (%zu > %u bytes)\n",
			sizeof(struct wim) + tlv_len(tlv->l),
			NRC_HIF_MAX_FRAME_LEN);
		return -EMSGSIZE;
	}

	/* Create WIM SKB from netlink attribute data */
	wim_skb = nrc_hal_ops_wim_alloc_skb(cmd, tlv_len(tlv->l));

	if (!wim_skb) {
		LOG_ERR("MCP: Failed to allocate WIM SKB\n");
		return -ENOMEM;
	}

	nrc_hal_ops_wim_skb_add_tlv(wim_skb, tlv->t, tlv->l, tlv->v);

	LOG_WIM("Sending WIM request cmd=%d, len=%d", cmd, wim_skb->len);

	wim_len = wim_skb->len;

	/* Send WIM request via MCP TX path and wait for response */
	ret = nrc_hal_ops_wim_send_sync(wim_skb, WIM_RESP_TIMEOUT * 30, true,
					&wim_resp);
	if (ret || !wim_resp) {
		return ret ? ret : -ETIMEDOUT;
	}

	nrc_mcp_traffic_count_tx_wim(wim_len);

	LOG_WIM("Received WIM response cmd=%d, resp=%d, len=%d", cmd,
		((struct wim_hdr *)wim_resp->data)->resp, wim_resp->len);

	skb_pull(wim_resp, sizeof(struct wim_hdr));

	*resp_out = wim_resp;
	return 0;
}

int nrc_mcp_process_wim_request_wait(int request_id, int resp_id, int cmd,
				     struct wim_tlv *tlv)
{
	struct sk_buff *wim_resp = NULL;
	struct mcp_priv *mcp = nrc_mcp_get_device();
	struct nrc_hif_device *hdev = mcp ? mcp->hdev : NULL;
	int ret;

	ret = nrc_mcp_wim_request_wait_resp(cmd, tlv, &wim_resp);
	if (ret == -ENOMEM || ret == -EMSGSIZE) {
		/* The request never left the host; say so as it is. */
		return ret;
	}

	if (!ret && wim_resp) {
		LOG_WIM("Forwarding WIM response to channel %s, len=%d",
			nrc_mcp_channel_id_to_str(resp_id), wim_resp->len);

		/* nrc_mcp_send_to_netlink will free the SKB */
		ret = nrc_mcp_send_to_netlink(resp_id, wim_resp, hdev, HIF_TYPE_WIM,
					      true);
		if (ret < 0) {
			LOG_ERR("Failed to send response to netlink channel %s err %d",
				nrc_mcp_channel_id_to_str(resp_id), ret);
		}

		/* Return success if we got a response, even if nrc_mcp_send_to_netlink failed */
		return 0;
	}

	LOG_ERR("WIM request timeout or failed for channel %s",
		nrc_mcp_channel_id_to_str(request_id));

	return -ETIMEDOUT;
}

/**
 * nrc_mcp_xmit_hif_frame - Transmit MCP frame via HIF
 * @subtype: HIF frame subtype
 * @data: Frame data payload
 * @len: Length of frame data
 * @hif_header_included: true if HIF header is already included in data, false otherwise
 *
 * Return: 0 on success, negative errno on failure.
 */
int nrc_mcp_xmit_hif_frame(int subtype, const u8 *data, u32 len,
			   bool hif_header_included)
{
	struct sk_buff *skb;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	u32 max_len;
	int ret;

	if (!hdev) {
		LOG_ERR("MCP: HIF device not available\n");
		return -ENODEV;
	}

	/* Cap the frame at the longest one the firmware will accept. It is the
	 * HIF payload that the firmware limits to NRC_HIF_MAX_FRAME_LEN (its
	 * MAX_MPDU, hal/nrc7394/hal_cspi.c), so the budget covers the HIF
	 * header too only when the caller has already included it; otherwise
	 * the HAL prepends the header and @len is payload alone. A longer
	 * frame is worse than useless: the target would drop it after the
	 * host had spent slots on it, and the slot budget itself
	 * (TX_SLOT_NUM_MAX * TX_SLOT_SIZE) is far larger, so this is the
	 * limit that actually bites. */
	max_len = NRC_HIF_MAX_FRAME_LEN;
	if (hif_header_included)
		max_len += sizeof(struct hif);
	if (len > max_len) {
		LOG_ERR("MCP: Frame too long for HIF TX (%u > %u bytes)\n",
			len, max_len);
		return -EMSGSIZE;
	}

	/* Optimized path: Allocate SKB for data only */
	skb = dev_alloc_skb(len);
	if (!skb) {
		LOG_ERR("MCP: Failed to allocate SKB for HIF frame\n");
		return -ENOMEM;
	}

	/* Track FRAME SKB allocation (TX path) */
	NRC_SKB_TRACK_ALLOC(hdev, skb, HIF_TYPE_FRAME, false, false);

	/* Copy frame data (HIF header added by HAL) */
	skb_put_data(skb, data, len);

	DBG_TX("MCP: TX via MCP queue, subtype=%d, len=%u, hif_header_included=%d",
	       subtype, len, hif_header_included);

	/* Transmit via MCP-specific HAL ops */
	ret = nrc_hal_ops_xmit_mcp_frame(subtype, skb, hif_header_included);
	if (ret < 0) {
		/* SKB already freed by HAL on error. The error goes back to
		 * the netlink doit only: frames the host library sends
		 * send-and-forget (auto-ack off) never report it to the
		 * application, so this line is the trace of the drop. */
		LOG_ERR("MCP: Failed to transmit via MCP queue: %d\n", ret);
		return ret;
	}

	/* Counted once queued, so a refused frame is not */
	nrc_trx_stats_mcp_tx();
	nrc_mcp_traffic_count_tx_frame(subtype, len);

	return 0;
}
