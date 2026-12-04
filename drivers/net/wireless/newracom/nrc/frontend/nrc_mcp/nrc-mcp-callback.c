// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC MCP Callback Implementation
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"
#include "mcp.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-interface.h"
#include "nrc-trx-stats.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-wim-types.h"

/* Local module headers */
#include "nrc-mcp-init.h"
#include "nrc-mcp-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-mcp-transmit.h"
#include "nrc-netlink-driver.h"

/* Forward declarations */
static int nrc_mcp_hal_callback_handler(struct nrc_hal_event_data *hal_event);
static int nrc_mcp_handle_wim_event(struct nrc_hal_event_data *event);

/* Helper function to convert MCP WIM event type to string */
static const char *mcp_event_to_str(int event_type)
{
	switch (event_type) {
	case WIM_EVENT_MCP_NEXT_GROUP:
		return "NEXT_GROUP";
	case WIM_EVENT_MCP_KEEP_ALIVE:
		return "KEEP_ALIVE";
	case WIM_EVENT_MCP_SCHEDULE_REPORT:
		return "SCHEDULE_REPORT";
	case WIM_EVENT_MCP_IMMEDIATE_REPORT:
		return "IMMEDIATE_REPORT";
	case WIM_EVENT_MCP_SLOT_PRESENCE:
		return "SLOT_PRESENCE";
	case WIM_EVENT_MCP_CHANNEL_CHANGED:
		return "CHANNEL_CHANGED";
	default:
		return "UNKNOWN";
	}
}

/**
 * nrc_mcp_handle_spi_irq - Handle SPI interrupt event
 * @event: HAL event data containing SPI interrupt information
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_mcp_handle_spi_irq(struct nrc_hal_event_data *event)
{
	if (!event) {
		ERR("Invalid event data for SPI IRQ");
		return -EINVAL;
	}

	VBS(CAT(BASIC), "SPI interrupt received");

	return 0;
}

/**
 * nrc_mcp_handle_rx_ready - Handle RX ready event from HAL
 * @event: HAL event data containing RX ready information
 *
 * Processes RX data packets that were forwarded from HAL intelligent routing.
 * HAL has already filtered the packets, so we only receive packets that
 * need MCP processing (HIF_TYPE_FRAME, HIF_TYPE_WIM, HIF_TYPE_LOG, etc.)
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_mcp_handle_rx_ready(struct nrc_hal_event_data *event)
{
	struct sk_buff *skb;
	struct nrc_hif_device *hdev;
	struct mcp_priv *mcp;
	struct hif *hif;
	int id = -1;

	if (!event || !event->data) {
		ERR("Invalid event data for RX ready");
		return -EINVAL;
	}

	/* The event hands the skb over: every path below frees it or
	 * passes it on, the refusals included. */
	skb = (struct sk_buff *)event->data;

	mcp = nrc_mcp_get_device();
	if (!mcp || !mcp->hdev) {
		ERR("MCP: device not available");
		NRC_SKB_TRACK_FREE(mcp ? mcp->hdev : NULL, skb, HIF_TYPE_FRAME,
				   true, false);
		return -EINVAL;
	}
	hdev = mcp->hdev;

	if (skb->len < sizeof(struct hif)) {
		ERR("Invalid SKB in RX ready event: len=%d", skb->len);
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, true, false);
		return -EINVAL;
	}

	hif = (struct hif *)skb->data;
	DBG_RX("MCP HIF type=%s(%u) subtype=%s(%u) len=%u skb_len=%u",
	       nrc_hif_type_str(hif->type), hif->type,
	       nrc_hif_subtype_str(hif->type, hif->subtype), hif->subtype,
	       hif->len, skb->len);

	skb_pull(skb, sizeof(*hif));

	if (hif->type == HIF_TYPE_FRAME &&
	    hif->subtype == HIF_FRAME_SUB_MCP_PROTOCOL) {
		id = CHAN_ID_PROTOCOL_F2H;
	}


	/* Per-MAC RX accounting: past the 16-byte frame header the payload
	 * (which is what gets forwarded on netlink) starts with the PHY meta
	 * FW prepends to the MAC header:
	 *   [16B frame header][struct nrc_mcp_rx_meta (12)][MAC header]
	 * The source address (address2) sits at MAC header offset 10.
	 */
	if (id == CHAN_ID_PROTOCOL_F2H &&
	    skb->len >= 16 + sizeof(struct nrc_mcp_rx_meta) + 16) {
		struct nrc_mcp_rx_meta *meta = (void *)(skb->data + 16);
		const u8 *machdr = (const u8 *)(meta + 1);

		nrc_mcp_sta_rx_update(machdr + 10, meta->rssi, meta->snr,
				      meta->mcs, meta->bandwidth, meta->size);
	}

	/* Peel off frame header. The 16 bytes must actually be there first:
	 * skb_pull() leaves a shorter skb untouched, which would then forward
	 * the frame header itself as payload. Drop such a frame even when its
	 * HIF checksum was valid. */
	if (skb->len < 16) {
		ERR("MCP RX: frame too short for 16-byte frame header (%u bytes)",
		    skb->len);
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return 0;
	}
	// skb_pull(skb, hdev->fw.info.rx_head_size - sizeof(struct hif));
	skb_pull(skb, 16);

	/* Forward to appropriate netlink channel based on HIF type/subtype */
	if (id >= 0) {
		/* nrc_mcp_send_to_netlink will free the SKB */
		nrc_mcp_send_to_netlink(id, skb, hdev, hif->type, true);
	} else {
		ERR("MCP RX: Cannot determine netlink channel ID for type=%s(%u), subtype=%s(%u)",
			nrc_hif_type_str(hif->type), hif->type,
			nrc_hif_subtype_str(hif->type, hif->subtype),
			hif->subtype);
		/* Track SKB free (RX path from SPI) */
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
	}
	return 0;
}

/**
 * nrc_mcp_handle_error - Handle error event
 * @event: HAL event data containing error information
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_mcp_handle_error(struct nrc_hal_event_data *event)
{
	if (!event) {
		ERR("Invalid event data for error");
		return -EINVAL;
	}

	return 0;
}

/**
 * nrc_mcp_handle_kick_txq - Handle TX queue kick request from HAL
 * @event: HAL event data containing network device pointer
 *
 * Return: 0, or -EINVAL when @event is NULL.
 */
static int __maybe_unused
nrc_mcp_handle_kick_txq(struct nrc_hal_event_data *event)
{
	if (!event) {
		ERR("Invalid event data for error");
		return -EINVAL;
	}

	return 0;
}

/* FW rebooted from WDT and lost the MCP setup: tell the application. */
static int nrc_mcp_handle_fw_ready_from_wdt(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct sk_buff *skb = dev_alloc_skb(sizeof(struct wim_tlv));
	struct wim_tlv *tlv;

	if (!skb)
		return -ENOMEM;
	NRC_SKB_TRACK_ALLOC(hdev, skb, HIF_TYPE_ND_WIM, false, false);

	tlv = skb_put(skb, sizeof(*tlv));
	tlv->t = TLV_TYPE_EVENT_FW_RESTARTED;
	tlv->l = 0;

	INFO("FW ready from WDT: ask the application to re-send its config");
	return nrc_mcp_send_to_netlink(CHAN_ID_EVENT, skb, hdev, HIF_TYPE_ND_WIM, false);
}

/**
 * nrc_mcp_hal_callback_handler - Handle HAL events
 * @hal_event: HAL event data
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_mcp_hal_callback_handler(struct nrc_hal_event_data *hal_event)
{
	int ret = 0;

	if (!hal_event) {
		ERR("Invalid HAL event data");
		return -EINVAL;
	}

	/* Dispatch to appropriate handler based on event type */
	switch (hal_event->type) {
	case NRC_HAL_EVT_SPI_IRQ:
		ret = nrc_mcp_handle_spi_irq(hal_event);
		break;
	case NRC_HAL_EVT_RX_READY:
		nrc_trx_stats_mcp_rx();
		ret = nrc_mcp_handle_rx_ready(hal_event);
		break;
	case NRC_HAL_EVT_ERROR:
		ret = nrc_mcp_handle_error(hal_event);
		break;
	case NRC_HAL_EVT_WIM_EVENT:
		nrc_trx_stats_mcp_rx();
		ret = nrc_mcp_handle_wim_event(hal_event);
		break;
	case NRC_HAL_EVT_TARGET_NOTI_FW_READY_FROM_WDT:
		ret = nrc_mcp_handle_fw_ready_from_wdt();
		break;
	default:
		DBG_MAC("Unknown HAL event type %d", hal_event->type);
		ret = -EINVAL;
		break;
	}

	return ret;
}

/**
 * nrc_mcp_handle_wim_event - Handle WIM event forwarded from HAL
 * @hal_event: HAL event data containing WIM event
 *
 * Process WIM events that require MCP layer handling. HAL processes local events
 * and forwards events with MCP layer dependencies to MCP.
 * MCP-specific events are processed and then forwarded to netlink for user space.
 *
 * Architecture Design:
 * - MCP-specific events need both kernel and user space processing
 * - Process MCP events in kernel, then forward to user space via netlink
 * - SKB is forwarded to netlink after kernel processing
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_mcp_handle_wim_event(struct nrc_hal_event_data *hal_event)
{
	struct sk_buff *skb = (struct sk_buff *)hal_event->data;
	struct hif *hif;
	struct wim *wim;
	struct nrc_hif_device *hdev;
	struct mcp_priv *mcp;
	int hif_type;
	int event_type;
	int id = -1;

	if (!skb || skb->len < sizeof(struct hif) + sizeof(struct wim)) {
		ERR("Invalid WIM event SKB");
		if (skb) {
			struct mcp_priv *mcp = nrc_mcp_get_device();
			/* Track WIM event SKB free */
			NRC_SKB_TRACK_FREE(mcp ? mcp->hdev : NULL, skb,
					   HIF_TYPE_WIM, true, false);
		}
		return -EINVAL;
	}

	hif = (struct hif *)skb->data;
	hif_type = hif->type;

	mcp = nrc_mcp_get_device();
	if (!mcp) {
		ERR("Device not available");
		/* Error drop: MCP device not available, use parsed hif type */
		NRC_SKB_TRACK_FREE(NULL, skb, hif_type, true, false);
		return -ENODEV;
	}
	hdev = mcp->hdev;

	skb_pull(skb, sizeof(*hif));
	wim = (struct wim *)skb->data;

	event_type = wim->event;

	/* Process MCP-specific events */
	switch (event_type) {
	case WIM_EVENT_MCP_NEXT_GROUP:
		/* One per TBTT while the SBR beacon runs: the firmware
		 * heartbeat that stats-based health checks key on. */
		nrc_trx_stats_mcp_event();
		id = CHAN_ID_EVENT;
		break;

	case WIM_EVENT_MCP_KEEP_ALIVE:
		id = CHAN_ID_EVENT;
		break;

	case WIM_EVENT_MCP_SCHEDULE_REPORT:
		id = CHAN_ID_PROTOCOL_EVENT;
		break;

	case WIM_EVENT_MCP_IMMEDIATE_REPORT:
		id = CHAN_ID_PROTOCOL_EVENT;
		break;

	case WIM_EVENT_MCP_SLOT_PRESENCE:
		/* For the station table only: firmware telling us which stations
		 * answered in their scheduled slots. Consumed here, never
		 * relayed - no application knows this event. */
		nrc_mcp_slot_presence(skb->data + sizeof(*wim),
				      skb->len - sizeof(*wim));
		skb_push(skb, sizeof(*hif));
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, true, false);
		return 0;

	case WIM_EVENT_MCP_CHANNEL_CHANGED:
		/* The AP finished an 11ah CSA and the radio is on the new channel:
		 * the application's channel is stale, so relay on the general event
		 * socket next to NEXT_GROUP (TLV_TYPE_EVENT_CHANNEL_CHANGED). */
		id = CHAN_ID_EVENT;
		break;

	default:
		break;
	}

	/* Forward to netlink for user space processing */
	if (id >= 0) {
		DBG_WIM("Forwarding event %s(%d) to channel %s(%d)",
			mcp_event_to_str(event_type), event_type,
			nrc_mcp_channel_id_to_str(id), id);
		skb_pull(skb, sizeof(*wim));
		/* nrc_mcp_send_to_netlink will free the SKB */
		nrc_mcp_send_to_netlink(id, skb, hdev, HIF_TYPE_WIM, true);
	} else {
		ERR("Unknown WIM event %s(%d), cannot determine netlink channel ID",
			mcp_event_to_str(event_type), event_type);
		skb_push(skb, sizeof(*hif));
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, true, false);
	}

	return 0;
}

/**
 * nrc_mcp_callback_init - Initialize MCP callback system
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_mcp_callback_init(void)
{
	int ret;

	ret = nrc_hal_register_callback(NRC_FRONTEND_MCP,
					nrc_mcp_hal_callback_handler);
	if (ret) {
		ERR("Failed to register HAL callback: %d", ret);
		return ret;
	}

	return 0;
}

/**
 * nrc_mcp_callback_cleanup - Cleanup MCP callback system
 */
void nrc_mcp_callback_cleanup(void)
{
	nrc_hal_unregister_callback(NRC_FRONTEND_MCP);
}
