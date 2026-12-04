/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * NRC Netlink Driver Interface
 *
 * Copyright (c) 2016-2025 Newracom, Inc.
 */

#ifndef _NRC_NETLINK_DRIVER_H_
#define _NRC_NETLINK_DRIVER_H_

#include <linux/types.h>

/* Packed attribute for structures */
#ifndef PACKED
#define PACKED __attribute__((packed))
#endif

/* ========================================================================
 * Netlink Channel Definitions
 * ======================================================================== */

/* Channel ID Definitions - Communication paths between host and firmware */
#define CHAN_ID_CONTROL_H2F (0) /* Control: Host → Firmware */
#define CHAN_ID_CONTROL_F2H (1) /* Control: Host ← Firmware */
#define CHAN_ID_DATA (2) /* Data: Host → Firmware */
#define CHAN_ID_EVENT (3) /* Event: Host ← Firmware */
#define CHAN_ID_PROTOCOL_H2F (4) /* Protocol: Host → Firmware */
#define CHAN_ID_PROTOCOL_F2H (5) /* Protocol: Host ← Firmware */
#define CHAN_ID_PROTOCOL_EVENT (6) /* Protocol Event: Host ← Firmware */
#define CHAN_ID_DRIVER_H2D (7) /* Driver: Host → Driver */
#define CHAN_ID_DRIVER_D2H (8) /* Driver: Host ← Driver */
#define CHAN_ID_HEALTH (9) /* Health: stateless request/response */
#define CHAN_ID_MAX (10) /* Maximum number of channels */

/* ========================================================================
 * Netlink Attribute and Operation Definitions
 * ======================================================================== */

/* Netlink Attributes */
#define ATTR_VERSION (1) /* Version attribute */
#define ATTR_REQUEST (1) /* Request attribute */
#define ATTR_RESPONSE (2) /* Response attribute */
#define ATTR_MAX (3) /* Maximum attribute value */

/* Netlink Operations */
#define OPS_INIT (0) /* Initialization operation */
#define OPS_REQUEST (1) /* Request operation */
#define OPS_MAX (2) /* Maximum operation value */

/* ========================================================================
 * TLV (Type-Length-Value) Definitions
 * ======================================================================== */

/* Control Channel TLVs - Configuration and Management */
#define TLV_TYPE_REQ_CONFIG_FREQ_BW \
	(0x1001) /* Request: Configure frequency/bandwidth */
#define TLV_TYPE_RSP_CONFIG_FREQ_BW \
	(0x1002) /* Response: Configure frequency/bandwidth */
#define TLV_TYPE_REQ_CONFIG_AP_MAC_ADDR \
	(0x1003) /* Request: Configure AP MAC address */
#define TLV_TYPE_RSP_CONFIG_AP_MAC_ADDR \
	(0x1004) /* Response: Configure AP MAC address */
#define TLV_TYPE_REQ_CONFIG_AP (0x1005) /* Request: Configure AP settings */
#define TLV_TYPE_RSP_CONFIG_AP (0x1006) /* Response: Configure AP settings */
#define TLV_TYPE_REQ_CONFIG_BEACON (0x1007) /* Request: Configure beacon */
#define TLV_TYPE_RSP_CONFIG_BEACON (0x1008) /* Response: Configure beacon */
#define TLV_TYPE_REQ_UPDATE_UTC (0x1009) /* Request: Update UTC time */
#define TLV_TYPE_RSP_UPDATE_UTC (0x100A) /* Response: Update UTC time */
#define TLV_TYPE_REQ_CONFIG_AP_DOWN (0x100B) /* Request: AP shutdown */
#define TLV_TYPE_RSP_CONFIG_AP_DOWN (0x100C) /* Response: AP shutdown */
#define TLV_TYPE_REQ_CONFIG_FOTA (0x100D) /* Request: Configure FOTA */
#define TLV_TYPE_RSP_CONFIG_FOTA (0x100E) /* Response: Configure FOTA */
/* Enable FOTA moved to 0x1058/0x1059; the request used to share 0x100E with
 * the CONFIG FOTA response above. The old ids stay reserved for pre-move
 * hosts, which the firmware still answers. */
#define TLV_TYPE_REQ_ENABLE_FOTA (0x1058) /* Request: Enable FOTA */
#define TLV_TYPE_RSP_ENABLE_FOTA (0x1059) /* Response: Enable FOTA */
#define TLV_TYPE_REQ_ENABLE_FOTA_LEGACY \
	(0x100E) /* Request: Enable FOTA (pre-move hosts) */
#define TLV_TYPE_RSP_ENABLE_FOTA_LEGACY \
	(0x100F) /* Response: Enable FOTA (pre-move hosts) */
#define TLV_TYPE_REQ_CONFIG_SBR_HW_VERSION \
	(0x1010) /* Request: Configure SBR HW version */
#define TLV_TYPE_RSP_CONFIG_SBR_HW_VERSION \
	(0x1011) /* Response: Configure SBR HW version */
#define TLV_TYPE_REQ_CONFIG_GROUP_WAKEUP \
	(0x1012) /* Request: Configure group wakeup */
#define TLV_TYPE_RSP_CONFIG_GROUP_WAKEUP \
	(0x1013) /* Response: Configure group wakeup */
#define TLV_TYPE_REQ_CONFIG_GROUP_TOP \
	(0x1014) /* Request: Configure group topology */
#define TLV_TYPE_RSP_CONFIG_GROUP_TOP \
	(0x1015) /* Response: Configure group topology */
#define TLV_TYPE_REQ_CONFIG_AP_UP (0x101A) /* Request: AP bring-up */
#define TLV_TYPE_RSP_CONFIG_AP_UP (0x101B) /* Response: AP bring-up */

/* Control Channel TLVs - Firmware Health Check
 * (mirror of umac/umac_mcp_types.h; the driver is TLV-agnostic on the
 * control channel, but the health channel handler inspects these)
 */
#define TLV_TYPE_REQ_FIRMWARE_PING (0x1024)
#define TLV_TYPE_RSP_FIRMWARE_PING (0x1025)

#define TLV_TYPE_REQ_CONFIG_RESET_OPERATION (0x1038)
#define TLV_TYPE_RSP_CONFIG_RESET_OPERATION (0x1039)
#define TLV_TYPE_REQ_ENABLE_RESET_OPERATION (0x103A)
#define TLV_TYPE_RSP_ENABLE_RESET_OPERATION (0x103B)

#define TLV_TYPE_REQ_CONFIG_SET_DEBUG_MODE (0x103C)
#define TLV_TYPE_RSP_CONFIG_SET_DEBUG_MODE (0x103D)
#define TLV_TYPE_REQ_ENABLE_SET_DEBUG_MODE (0x103E)
#define TLV_TYPE_RSP_ENABLE_SET_DEBUG_MODE (0x103F)

/* Data Channel TLVs - Scheduling and Power Management */
#define TLV_TYPE_REQ_SCHEDULE_WAKEUP (0x2001) /* Request: Schedule wakeup */
#define TLV_TYPE_REQ_SCHEDULE_SUBGROUP_WAKEUP \
	(0x2002) /* Request: Schedule subgroup wakeup */
#define TLV_TYPE_REQ_SCHEDULE_DATA_WAKEUP \
	(0x2003) /* Request: Schedule data wakeup */

/* Event Channel TLVs - Status and Notifications */
#define TLV_TYPE_EVENT_NEXT_GROUP (0x4000) /* Event: Next group notification */
#define TLV_TYPE_EVENT_SCHEDULE_REPORT (0x4001) /* Event: Schedule report */
#define TLV_TYPE_EVENT_IMMEDIATE_REPORT (0x4002) /* Event: Immediate report */
#define TLV_TYPE_EVENT_KEEP_ALIVE (0x4003) /* Event: Keep alive */
/* 0x4004 is TLV_TYPE_EVENT_SLOT_PRESENCE (firmware-side only: consumed by the
 * driver for the station table, never relayed to an application). */
#define TLV_TYPE_EVENT_CHANNEL_CHANGED (0x4005) /* Event: operating channel changed after a CSA (relayed on CHAN_ID_EVENT) */
#define TLV_TYPE_EVENT_FW_RESTARTED (0x4006) /* Event: FW rebooted from WDT, re-send the MCP config (driver-made, no value) */

/* Driver Channel TLVs - Driver Management */
#define TLV_TYPE_DRIVER_FIRMWARE (0x5001) /* Driver: Firmware management */
#define TLV_TYPE_DRIVER_SET_LOG (0x5003) /* Driver: Set logging */
#define TLV_TYPE_DRIVER_REQ_CREDIT (0x5005) /* Driver: Request credit */
#define TLV_TYPE_DRIVER_RSP_CREDIT (0x5006) /* Driver: Response credit */
#define TLV_TYPE_DRIVER_RAW_PACKET \
	(0x5007) /* Raw HIF packet with pre-built header */

typedef struct {
	uint16_t length; /* Total packet length including HIF header */
	uint8_t data[0]; /* Raw packet data (HIF header + payload) */
} PACKED driver_raw_packet_t;

/* Driver Channel TLVs - Health Check */
#define TLV_TYPE_REQ_DRIVER_PING (0x5008)
#define TLV_TYPE_RSP_DRIVER_PING (0x5009)
/* Health channel only: monotonic TRX counter snapshot */
#define TLV_TYPE_REQ_TRX_STATS (0x500A)
#define TLV_TYPE_RSP_TRX_STATS (0x500B)

/* ========================================================================
 * Health Channel (CHAN_ID_HEALTH) Definitions
 *
 * Stateless request/response channel for external health monitors:
 * replies are delivered with genlmsg_reply() to the requester's
 * portid/seq, so no OPS_INIT registration is required and the channel
 * cannot hijack responses of the other channels. Runtime failures are
 * reported in-band via the status byte below (a negative doit return is
 * reserved for malformed requests).
 *
 * The channel never performs a firmware round-trip: firmware aliveness
 * is judged from the passive TRX counters (see nrc-trx-stats.h), which
 * the monitor samples with TLV_TYPE_REQ_TRX_STATS. Nothing here can
 * block on - or collide over - the shared WIM control slot.
 * ======================================================================== */

/* Health status codes: first payload byte of a health channel response.
 * 0 == healthy, which keeps the legacy 1-byte ping responses compatible.
 */
#define NRC_HEALTH_OK (0) /* Healthy */
#define NRC_HEALTH_FW_TIMEOUT (1) /* WIM request timed out */
#define NRC_HEALTH_DRV_NOT_READY (2) /* HAL not attached or not started */
#define NRC_HEALTH_TX_FAIL (3) /* Enqueue refused (e.g. REBOOT/STOP) */

/* Unknown value marker for the enum-typed fields below */
#define NRC_HEALTH_FIELD_UNKNOWN (0xFF)

/* Extended ping response payload used on the health channel
 * (TLV_TYPE_RSP_DRIVER_PING, and synthesized TLV_TYPE_RSP_FIRMWARE_PING
 * on failure). Byte 0 (status) stays compatible with the legacy 1-byte
 * dummy response; tlv->l (1 vs 8) disambiguates the two forms.
 */
typedef struct {
	uint8_t status; /* NRC_HEALTH_* */
	uint8_t drv_state; /* enum NRC_DRV_STATE, 0xFF if unknown */
	uint8_t ps_state; /* enum NRC_PS_STATE, 0xFF if unknown */
	uint8_t ps_mode; /* enum NRC_PS_MODE, 0xFF if unknown */
	uint16_t fw_tx_slot; /* hdev->slot[TX_SLOT].count */
	uint16_t fw_rx_slot; /* hdev->slot[RX_SLOT].count */
} PACKED health_ping_rsp_t;

/* TRX counter snapshot (TLV_TYPE_RSP_TRX_STATS). Counters are monotonic
 * within one firmware epoch and reset on every firmware (re)download; a
 * value smaller than the previous sample therefore means "chip was
 * reloaded", not "traffic went backwards". Ages are 0xFFFFFFFF when the
 * event has not happened in this epoch. mcp_active latches once the first
 * NEXT_GROUP TBTT event is seen: only then is a stalled mcp_event_age a
 * sign of firmware death rather than of an unconfigured MCP.
 */
typedef struct {
	uint8_t status; /* NRC_HEALTH_* */
	uint8_t drv_state; /* enum NRC_DRV_STATE, 0xFF if unknown */
	uint8_t ps_state; /* enum NRC_PS_STATE, 0xFF if unknown */
	uint8_t mcp_active; /* NEXT_GROUP seen in this FW epoch */
	uint32_t hif_rx_age_ms; /* since any FW->host frame */
	uint32_t mcp_event_age_ms; /* since the last NEXT_GROUP */
	uint64_t hif_rx; /* all FW->host HIF frames */
	uint64_t hif_tx; /* all host->FW HIF frames */
	uint64_t wlan_rx; /* wlan frontend RX */
	uint64_t wlan_tx; /* wlan frontend TX */
	uint64_t mcp_rx; /* mcp frontend RX */
	uint64_t mcp_tx; /* mcp frontend TX */
	uint64_t mcp_event; /* NEXT_GROUP count (one per TBTT) */

	/* --- appended: application (gateway) liveness ------------------
	 * Optional tail: readers must accept a response that ends before
	 * these fields (older driver) and ignore anything past them.
	 * The app is a consumer, so its health shows in whether our event
	 * deliveries land: nl_tx_fail rising with no fresh nl_tx_ok means a
	 * socket nobody drains. nl_connected says a portid was ever
	 * registered; nl_rx_cmd counts requests it sent us. Unlike the FW
	 * counters these survive a firmware epoch change - the app does. */
	uint64_t nl_tx_ok;
	uint64_t nl_tx_fail;
	uint64_t nl_rx_cmd;
	uint32_t nl_tx_ok_age_ms;
	uint32_t nl_tx_fail_age_ms;
	uint32_t nl_rx_cmd_age_ms;
	uint8_t nl_connected;

	/* --- appended: firmware watchdog reboots since the module load ---
	 * Optional tail as above. Not reset with the epoch: a firmware that
	 * asserts and is rebooted over and over restarts every counter
	 * above each time, which reads as a series of fresh starts; this
	 * one climbs. */
	uint32_t fw_wdt;
} PACKED health_trx_stats_rsp_t;

/* ========================================================================
 * Function Prototypes and External Interface
 * ======================================================================== */

/* Forward declarations */
struct nrc_hif_device; /* Host Interface Device structure */
struct sk_buff; /* Socket buffer structure */

/**
 * nrc_mcp_netlink_driver_init - Initialize netlink driver interface
 * @hdev: Host interface device pointer
 *
 * Initializes the netlink driver communication interface for MCP
 * (Multi-Channel Protocol) operations.
 *
 * Return: 0 on success, negative error code on failure
 */
int nrc_mcp_netlink_driver_init(struct nrc_hif_device *hdev);

/**
 * nrc_mcp_netlink_driver_exit - Cleanup netlink driver interface
 *
 * Performs cleanup and releases resources allocated by nrc_mcp_netlink_driver_init().
 */
void nrc_mcp_netlink_driver_exit(void);

/**
 * nrc_mcp_send_to_netlink - Send data to netlink socket
 * @id: Channel ID for the message
 * @skb: Socket buffer containing the data to send
 * @hdev: NRC HIF device for tracking SKB statistics
 * @hif_type: HIF type for SKB statistics tracking
 * @is_rx_path: true if SKB was allocated in RX path, false for TX path
 *
 * Transmits data through the specified netlink channel.
 * The SKB will be freed by this function.
 *
 * Return: 0 on success, negative error code on failure
 */
int nrc_mcp_send_to_netlink(int id, struct sk_buff *skb, struct nrc_hif_device *hdev,
			    u8 hif_type, bool is_rx_path);

#endif /* _NRC_NETLINK_DRIVER_H_ */
