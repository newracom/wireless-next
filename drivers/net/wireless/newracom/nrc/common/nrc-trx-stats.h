/* SPDX-License-Identifier: ISC */
/*
 * Copyright (c) 2016-2026 Newracom, Inc.
 *
 * NRC TRX statistics - monotonic host<->firmware traffic counters.
 *
 * Passive liveness evidence: every FW->host frame proves the chip's host
 * interface is running, and every MCP NEXT_GROUP event (one per TBTT while
 * the SBR beacon is up) proves the MCP scheduler is running. The health
 * channel and the legacy firmware-ping interception both judge firmware
 * aliveness from these counters instead of a WIM round-trip, so nothing
 * touches the shared WIM control slot and a dead firmware never blocks
 * the netlink channels.
 *
 * The store lives in nrc_core because both frontends already depend on it:
 * nrc_wlan and nrc_mcp increment their own counters through the exported
 * helpers, the core counts the HIF totals itself, and the nrc_mcp health
 * channel reads everything back with one snapshot call.
 *
 * Counters are FW-epoch scoped: a firmware (re)download resets them all,
 * including the mcp_active latch - after a WDT reboot the MCP schedule is
 * gone until the gateway reconfigures it, and a stale latch would turn
 * that silence into a false "firmware dead".
 */

#ifndef _NRC_TRX_STATS_H_
#define _NRC_TRX_STATS_H_

#include <linux/types.h>

/* Age reported when the corresponding event has never happened
 * in the current FW epoch. */
#define NRC_TRX_AGE_NEVER (0xFFFFFFFFu)

struct nrc_trx_stats_snap {
	u64 hif_rx;    /* core: every FW->host HIF frame */
	u64 hif_tx;    /* core: every host->FW HIF frame enqueued */
	u64 wlan_rx;   /* nrc_wlan: frames delivered to mac80211 */
	u64 wlan_tx;   /* nrc_wlan: frames from mac80211 */
	u64 mcp_rx;    /* nrc_mcp: frames/events entering the MCP frontend */
	u64 mcp_tx;    /* nrc_mcp: frames sent through the MCP queue */
	u64 mcp_event; /* nrc_mcp: NEXT_GROUP events = one per TBTT */
	u32 hif_rx_age_ms;    /* since the last FW->host frame, NEVER if none */
	u32 mcp_event_age_ms; /* since the last NEXT_GROUP, or since the AP
			       * beacon or the MCP AP came back on if that
			       * is newer; NEVER if none */
	bool mcp_active;      /* a NEXT_GROUP was seen in this FW epoch;
			       * reported false while the AP beacon is off
			       * or the MCP AP is down */
	bool mcp_suspended;   /* seen, but the beacon is off or the MCP AP
			       * down: the contract is suspended, not absent
			       * (driver-internal, not on the health wire) */

	/* Application (gateway) liveness, seen from the netlink boundary.
	 * The app is a consumer we cannot poll, but every event we unicast to
	 * it reports back: success means it is draining its socket, -ENOBUFS
	 * means it stopped reading (wedged). An event for a client that
	 * registered and has since closed its socket counts as a failure too. */
	u64 nl_tx_ok;    /* events delivered to the app */
	u64 nl_tx_fail;  /* deliveries refused (app not reading / gone) */
	u64 nl_rx_cmd;   /* requests the app sent us */
	u32 nl_tx_ok_age_ms;
	u32 nl_tx_fail_age_ms;
	u32 nl_rx_cmd_age_ms;
	bool nl_connected; /* some channel was registered since the module load */

	/* Firmware watchdog reboots since the module load (core: WDT_EXPIRED).
	 * Survives the epoch reset, as the nl_* counters do: a firmware that
	 * crash-loops resets every per-epoch counter on each reboot, so only
	 * this one shows it. */
	u64 fw_wdt;
};

/* increment helpers (exported; safe from any context) */
void nrc_trx_stats_hif_rx(void);
void nrc_trx_stats_hif_tx(void);
void nrc_trx_stats_wlan_rx(void);
void nrc_trx_stats_wlan_tx(void);
void nrc_trx_stats_mcp_rx(void);
void nrc_trx_stats_mcp_tx(void);
void nrc_trx_stats_mcp_event(void);

/* AP beacon on/off (nrc_wlan, BSS_CHANGED_BEACON_ENABLED on the AP vif,
 * P2P GO included): mcp_active only holds while the beacon is on - see
 * nrc_trx_stats_beacon. One global flag for the MCP AP's beacon; mesh and
 * IBSS beacons are deliberately not reported (see nrc_mac_bss_info_changed). */
void nrc_trx_stats_beacon(bool enabled);

/* MCP AP down/up: nrc_mcp calls this when the application sends the MCP
 * request TLV_TYPE_REQ_CONFIG_AP_DOWN (up = false), or TLV_TYPE_REQ_CONFIG_AP
 * or TLV_TYPE_REQ_CONFIG_AP_UP (up = true); these are MCP protocol message
 * types (nrc-netlink-driver.h), not build options. The same gate as the
 * beacon one and independent of it - either suspends mcp_active.
 */
void nrc_trx_stats_mcp_ap(bool up);

/* application/netlink boundary (see nl_* in the snapshot) */
void nrc_trx_stats_nl_deliver(bool ok);
void nrc_trx_stats_nl_cmd(void);
void nrc_trx_stats_nl_connected(void);

/* core: the firmware watchdog expired (the chip reboots) */
void nrc_trx_stats_fw_wdt(void);

/* FW epoch boundary: firmware (re)download */
void nrc_trx_stats_reset(void);

void nrc_trx_stats_snapshot(struct nrc_trx_stats_snap *out);

/* debugfs ("trx_stats" under the core root); no-ops without CONFIG_DEBUG_FS */
void nrc_trx_stats_debugfs_init(struct dentry *root);

#endif /* _NRC_TRX_STATS_H_ */
