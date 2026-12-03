/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC MCP Debug Header - MCP Frontend debug interface
 */

#ifndef _NRC_MCP_DEBUG_H_
#define _NRC_MCP_DEBUG_H_

#include <linux/device.h>
#include <linux/if_ether.h>	/* ETH_ALEN */

/* Include common debug interface */
#include "nrc-debug-common.h"

/* MCP layer aliases */
#ifndef ERR_MCP
#define ERR_MCP(fmt, ...) ERR(fmt, ##__VA_ARGS__)
#endif
#ifndef WARN_MCP
#define WARN_MCP(fmt, ...) WRN(fmt, ##__VA_ARGS__)
#endif
#ifndef INFO_MCP
#define INFO_MCP(fmt, ...) INFO(fmt, ##__VA_ARGS__)
#endif
#ifndef DBG_MCP
#define DBG_MCP(fmt, ...) DBG(CAT(BASIC), fmt, ##__VA_ARGS__)
#endif
#ifndef VBS_MCP
#define VBS_MCP(fmt, ...) VBS(CAT(BASIC), fmt, ##__VA_ARGS__)
#endif


/* Forward declarations */
struct mcp_priv;

/* MCP debug macros:
 * Messages carry the SPI device prefix; ERR/WARN add function:line.
 * Use generic INFO/WARN/ERR from nrc-debug-common.h directly.
 */

/* MCP Debug Functions */
void nrc_mcp_init_debugfs(struct mcp_priv *mcp);
void nrc_mcp_exit_debugfs(struct mcp_priv *mcp);

/* MCP Traffic Accounting
 * Transport-level counters only (HIF subtype / netlink channel).
 * Payload contents are never inspected.
 */
void nrc_mcp_traffic_count_tx_frame(int subtype, u32 len);
void nrc_mcp_traffic_count_tx_wim(u32 len);
void nrc_mcp_traffic_count_rx(int chan_id, u32 len);

/* PHY metadata FW prepends to each MCP RX frame, immediately before the
 * MAC header (nrc_mcp_rxframe_info_t in umac_mcp_types.h). Together with
 * the 4-byte struct frame_hdr it forms the 16-byte RX frame header.
 */
struct nrc_mcp_rx_meta {
	u32 size;
	u8 bandwidth;
	u8 mcs;
	s8 snr;
	s8 rssi;
	u32 arrival_ts;
} __packed;

/* MCP per-MAC station table
 * Keyed on the source MAC of received MCP frames; stores only what the stack
 * observes on its own - PHY meta, timestamps, byte/frame counts - plus, from
 * the firmware's slot-presence event, when the station last ran its scheduled
 * traffic. No vendor payload is examined. Exposed at
 * nrc/<dev>/mcp/stations in debugfs.
 */
void nrc_mcp_sta_rx_update(const u8 *addr, s8 rssi, s8 snr, u8 mcs, u8 bw,
			   u32 len);

/* Slot-presence event payload, mirroring the firmware's
 * slot_presence_event_t (TLV_TYPE_EVENT_SLOT_PRESENCE).
 */
struct nrc_mcp_slot_entry {
	u8 addr[ETH_ALEN];
	s8 rssi;
	u8 answered;
} __packed;

struct nrc_mcp_slot_event {
	u8 group_id;
	u8 n_entry;
	u16 reserved;
	struct nrc_mcp_slot_entry entry[];
} __packed;

/* Feed one WIM_EVENT_MCP_SLOT_PRESENCE event (TLV header included) into the
 * station table. */
void nrc_mcp_slot_presence(const void *tlv, unsigned int len);

#endif /* _NRC_MCP_DEBUG_H_ */
