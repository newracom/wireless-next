/* SPDX-License-Identifier: ISC */
/*
 * Copyright (c) 2016-2026 Newracom, Inc.
 *
 * NRC TRX statistics - see nrc-trx-stats.h for the design.
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/atomic.h>
#include <linux/jiffies.h>
#include <linux/debugfs.h>
#include <linux/seq_file.h>

#include "nrc-trx-stats.h"

/* atomic64 works on 32-bit ARM too (generic fallback), and the increment
 * sites are per-frame, not per-byte - cheap enough for this datapath. */
static struct {
	atomic64_t hif_rx, hif_tx;
	atomic64_t wlan_rx, wlan_tx;
	atomic64_t mcp_rx, mcp_tx;
	atomic64_t mcp_event;
	atomic64_t nl_tx_ok, nl_tx_fail, nl_rx_cmd;
	/* firmware watchdog reboots since the module load - not reset with
	 * the epoch (each one starts a new epoch): a firmware that asserts
	 * over and over re-baselines every other counter, this one climbs */
	atomic64_t fw_wdt;
	/* jiffies of the most recent event, 0 = never in this epoch.
	 * unsigned long: word-sized, so READ/WRITE_ONCE is atomic. */
	unsigned long last_hif_rx;
	unsigned long last_mcp_event;
	unsigned long last_nl_tx_ok;
	unsigned long last_nl_tx_fail;
	unsigned long last_nl_rx_cmd;
	bool mcp_active;
	/* The AP vif has its beacon switched off (hostapd disabling the AP,
	 * a DFS CAC): the firmware owes no NEXT_GROUP while it lasts, so the
	 * snapshot reports the contract suspended. The latch itself is left
	 * alone - gating on the read side means a NEXT_GROUP racing the
	 * beacon edge cannot leave a stale latch behind. last_beacon_on
	 * starts the stall clock over when the beacon comes back. */
	bool beacon_off;
	unsigned long last_beacon_on;
	/* The application took the MCP AP down (MCP request
	 * TLV_TYPE_REQ_CONFIG_AP_DOWN, see nrc_trx_stats_mcp_ap): the firmware
	 * stops the SBR beacon, and NEXT_GROUP with it, until the AP is
	 * configured again. Same read-side gate as beacon_off and independent
	 * of it (either one suspends the contract); last_ap_up starts the
	 * stall clock over when the AP comes back. */
	bool ap_down;
	unsigned long last_ap_up;
	bool nl_connected;
} trx;

#define INC_STAMP(counter, stamp_field)                     \
	do {                                                \
		atomic64_inc(&trx.counter);                 \
		WRITE_ONCE(trx.stamp_field, jiffies | 1UL); \
	} while (0)
/* "| 1" keeps a stamp that lands exactly on 0 from reading as "never" */

void nrc_trx_stats_hif_rx(void)
{
	INC_STAMP(hif_rx, last_hif_rx);
}
EXPORT_SYMBOL(nrc_trx_stats_hif_rx);

void nrc_trx_stats_hif_tx(void)
{
	atomic64_inc(&trx.hif_tx);
}
EXPORT_SYMBOL(nrc_trx_stats_hif_tx);

void nrc_trx_stats_wlan_rx(void)
{
	atomic64_inc(&trx.wlan_rx);
}
EXPORT_SYMBOL(nrc_trx_stats_wlan_rx);

void nrc_trx_stats_wlan_tx(void)
{
	atomic64_inc(&trx.wlan_tx);
}
EXPORT_SYMBOL(nrc_trx_stats_wlan_tx);

void nrc_trx_stats_mcp_rx(void)
{
	atomic64_inc(&trx.mcp_rx);
}
EXPORT_SYMBOL(nrc_trx_stats_mcp_rx);

void nrc_trx_stats_mcp_tx(void)
{
	atomic64_inc(&trx.mcp_tx);
}
EXPORT_SYMBOL(nrc_trx_stats_mcp_tx);

void nrc_trx_stats_mcp_event(void)
{
	INC_STAMP(mcp_event, last_mcp_event);
	/* This heartbeat supersedes any gate re-enable as the stall clock, so
	 * retire the re-enable stamps: left in place, one months old would
	 * read as newer than every NEXT_GROUP once 32-bit jiffies ran 2^31
	 * past it (time_after wraps), and the snapshot would age from it. The
	 * heartbeat stamp is published first: a reader that sees a re-enable
	 * stamp cleared also sees the NEXT_GROUP that retired it. */
	if (READ_ONCE(trx.last_beacon_on) || READ_ONCE(trx.last_ap_up)) {
		smp_wmb();
		WRITE_ONCE(trx.last_beacon_on, 0UL);
		WRITE_ONCE(trx.last_ap_up, 0UL);
	}
	/* Plain store: readers only need it to become true eventually,
	 * and the reset path is the only writer of false. */
	WRITE_ONCE(trx.mcp_active, true);
}
EXPORT_SYMBOL(nrc_trx_stats_mcp_event);

void nrc_trx_stats_beacon(bool enabled)
{
	if (!enabled) {
		/* The firmware stops NEXT_GROUP with the beacon, so its
		 * silence says nothing about its health: suspend the heartbeat
		 * contract (read side, see nrc_trx_stats_snapshot) for as long
		 * as the beacon is off. */
		WRITE_ONCE(trx.beacon_off, true);
		return;
	}

	if (!READ_ONCE(trx.beacon_off))
		return;
	/* Beacon back on: the contract resumes where it stood, but its clock
	 * starts now - the MCP schedule gets a full stall window to come back
	 * before its silence counts. A schedule that never returns (nothing
	 * reconfigured it) is then still caught, as before this gate. The
	 * stamp is published before the gate opens, so a reader that sees the
	 * beacon on also sees the fresh clock. */
	WRITE_ONCE(trx.last_beacon_on, jiffies | 1UL);
	smp_wmb();
	WRITE_ONCE(trx.beacon_off, false);
}
EXPORT_SYMBOL(nrc_trx_stats_beacon);

void nrc_trx_stats_mcp_ap(bool up)
{
	if (!up) {
		/* No beacon, so no NEXT_GROUP, while the MCP AP is down:
		 * suspend the contract exactly as the beacon gate does. */
		WRITE_ONCE(trx.ap_down, true);
		return;
	}

	if (!READ_ONCE(trx.ap_down))
		return;
	/* AP configured again: resume with a fresh stall clock, published
	 * before the gate opens (see nrc_trx_stats_beacon). */
	WRITE_ONCE(trx.last_ap_up, jiffies | 1UL);
	smp_wmb();
	WRITE_ONCE(trx.ap_down, false);
}
EXPORT_SYMBOL(nrc_trx_stats_mcp_ap);

void nrc_trx_stats_nl_deliver(bool ok)
{
	if (ok)
		INC_STAMP(nl_tx_ok, last_nl_tx_ok);
	else
		INC_STAMP(nl_tx_fail, last_nl_tx_fail);
}
EXPORT_SYMBOL(nrc_trx_stats_nl_deliver);

void nrc_trx_stats_nl_cmd(void)
{
	INC_STAMP(nl_rx_cmd, last_nl_rx_cmd);
	/* a request can only come from a connected client */
	WRITE_ONCE(trx.nl_connected, true);
}
EXPORT_SYMBOL(nrc_trx_stats_nl_cmd);

void nrc_trx_stats_nl_connected(void)
{
	WRITE_ONCE(trx.nl_connected, true);
}
EXPORT_SYMBOL(nrc_trx_stats_nl_connected);

void nrc_trx_stats_fw_wdt(void)
{
	atomic64_inc(&trx.fw_wdt);
}
EXPORT_SYMBOL(nrc_trx_stats_fw_wdt);

void nrc_trx_stats_reset(void)
{
	atomic64_set(&trx.hif_rx, 0);
	atomic64_set(&trx.hif_tx, 0);
	atomic64_set(&trx.wlan_rx, 0);
	atomic64_set(&trx.wlan_tx, 0);
	atomic64_set(&trx.mcp_rx, 0);
	atomic64_set(&trx.mcp_tx, 0);
	atomic64_set(&trx.mcp_event, 0);
	WRITE_ONCE(trx.last_hif_rx, 0UL);
	WRITE_ONCE(trx.last_mcp_event, 0UL);
	WRITE_ONCE(trx.mcp_active, false);
	WRITE_ONCE(trx.last_beacon_on, 0UL);
	WRITE_ONCE(trx.last_ap_up, 0UL);
	/* A new firmware starts with no MCP AP configured, and the cleared
	 * latch already holds the contract off until its first NEXT_GROUP,
	 * so the AP-down gate goes with the epoch. It opens last: a reader
	 * that sees it open also sees the latch cleared. (beacon_off stays -
	 * the beacon state belongs to mac80211, not to the firmware.) */
	smp_wmb();
	WRITE_ONCE(trx.ap_down, false);
	/* The netlink counters describe the application, not the chip, so a
	 * firmware epoch change must not clear them - the app outlives a FW
	 * reload, and zeroing here would read as "app just disconnected". */
}
EXPORT_SYMBOL(nrc_trx_stats_reset);

static u32 stamp_age_ms(unsigned long stamp)
{
	if (!stamp)
		return NRC_TRX_AGE_NEVER;
	return jiffies_to_msecs(jiffies - stamp);
}

void nrc_trx_stats_snapshot(struct nrc_trx_stats_snap *out)
{
	out->hif_rx = atomic64_read(&trx.hif_rx);
	out->hif_tx = atomic64_read(&trx.hif_tx);
	out->wlan_rx = atomic64_read(&trx.wlan_rx);
	out->wlan_tx = atomic64_read(&trx.wlan_tx);
	out->mcp_rx = atomic64_read(&trx.mcp_rx);
	out->mcp_tx = atomic64_read(&trx.mcp_tx);
	out->mcp_event = atomic64_read(&trx.mcp_event);
	out->hif_rx_age_ms = stamp_age_ms(READ_ONCE(trx.last_hif_rx));
	{
		/* Gates first, then the re-enable stamps, then the heartbeat
		 * stamp: a gate seen open implies its fresh re-enable stamp
		 * (smp_wmb in nrc_trx_stats_beacon / _mcp_ap), and a re-enable
		 * stamp seen cleared implies the NEXT_GROUP that retired it
		 * (smp_wmb in nrc_trx_stats_mcp_event). While the beacon is off
		 * or the MCP AP is down no heartbeat is owed; once it is back,
		 * the re-enable counts as the latest life sign until the next
		 * NEXT_GROUP retires it. */
		bool beacon_off = READ_ONCE(trx.beacon_off);
		bool ap_down = READ_ONCE(trx.ap_down);
		bool latched;
		unsigned long ev_stamp, on_stamp, up_stamp;

		smp_rmb();
		on_stamp = READ_ONCE(trx.last_beacon_on);
		up_stamp = READ_ONCE(trx.last_ap_up);
		smp_rmb();
		ev_stamp = READ_ONCE(trx.last_mcp_event);
		if (on_stamp && (!ev_stamp || time_after(on_stamp, ev_stamp)))
			ev_stamp = on_stamp;
		if (up_stamp && (!ev_stamp || time_after(up_stamp, ev_stamp)))
			ev_stamp = up_stamp;
		out->mcp_event_age_ms = stamp_age_ms(ev_stamp);
		latched = READ_ONCE(trx.mcp_active);
		out->mcp_active = latched && !beacon_off && !ap_down;
		out->mcp_suspended = latched && (beacon_off || ap_down);
	}
	out->nl_tx_ok = atomic64_read(&trx.nl_tx_ok);
	out->nl_tx_fail = atomic64_read(&trx.nl_tx_fail);
	out->nl_rx_cmd = atomic64_read(&trx.nl_rx_cmd);
	out->nl_tx_ok_age_ms = stamp_age_ms(READ_ONCE(trx.last_nl_tx_ok));
	out->nl_tx_fail_age_ms = stamp_age_ms(READ_ONCE(trx.last_nl_tx_fail));
	out->nl_rx_cmd_age_ms = stamp_age_ms(READ_ONCE(trx.last_nl_rx_cmd));
	out->nl_connected = READ_ONCE(trx.nl_connected);
	out->fw_wdt = atomic64_read(&trx.fw_wdt);
}
EXPORT_SYMBOL(nrc_trx_stats_snapshot);

#ifdef CONFIG_DEBUG_FS
static int trx_stats_show(struct seq_file *s, void *unused)
{
	struct nrc_trx_stats_snap snap;

	nrc_trx_stats_snapshot(&snap);

	seq_printf(s, "hif_rx: %llu\n", snap.hif_rx);
	seq_printf(s, "hif_tx: %llu\n", snap.hif_tx);
	seq_printf(s, "wlan_rx: %llu\n", snap.wlan_rx);
	seq_printf(s, "wlan_tx: %llu\n", snap.wlan_tx);
	seq_printf(s, "mcp_rx: %llu\n", snap.mcp_rx);
	seq_printf(s, "mcp_tx: %llu\n", snap.mcp_tx);
	seq_printf(s, "mcp_event: %llu\n", snap.mcp_event);
	if (snap.hif_rx_age_ms == NRC_TRX_AGE_NEVER)
		seq_puts(s, "hif_rx_age_ms: never\n");
	else
		seq_printf(s, "hif_rx_age_ms: %u\n", snap.hif_rx_age_ms);
	if (snap.mcp_event_age_ms == NRC_TRX_AGE_NEVER)
		seq_puts(s, "mcp_event_age_ms: never\n");
	else
		seq_printf(s, "mcp_event_age_ms: %u\n", snap.mcp_event_age_ms);
	seq_printf(s, "mcp_active: %d\n", snap.mcp_active);
	seq_printf(s, "mcp_suspended: %d\n", snap.mcp_suspended);
	seq_printf(s, "nl_tx_ok: %llu\n", snap.nl_tx_ok);
	seq_printf(s, "nl_tx_fail: %llu\n", snap.nl_tx_fail);
	seq_printf(s, "nl_rx_cmd: %llu\n", snap.nl_rx_cmd);
	if (snap.nl_tx_ok_age_ms == NRC_TRX_AGE_NEVER)
		seq_puts(s, "nl_tx_ok_age_ms: never\n");
	else
		seq_printf(s, "nl_tx_ok_age_ms: %u\n", snap.nl_tx_ok_age_ms);
	if (snap.nl_tx_fail_age_ms == NRC_TRX_AGE_NEVER)
		seq_puts(s, "nl_tx_fail_age_ms: never\n");
	else
		seq_printf(s, "nl_tx_fail_age_ms: %u\n", snap.nl_tx_fail_age_ms);
	if (snap.nl_rx_cmd_age_ms == NRC_TRX_AGE_NEVER)
		seq_puts(s, "nl_rx_cmd_age_ms: never\n");
	else
		seq_printf(s, "nl_rx_cmd_age_ms: %u\n", snap.nl_rx_cmd_age_ms);
	seq_printf(s, "nl_connected: %d\n", snap.nl_connected);
	seq_printf(s, "fw_wdt: %llu\n", snap.fw_wdt);

	return 0;
}
DEFINE_SHOW_ATTRIBUTE(trx_stats);

void nrc_trx_stats_debugfs_init(struct dentry *root)
{
	debugfs_create_file("trx_stats", 0444, root, NULL, &trx_stats_fops);
}
#else
void nrc_trx_stats_debugfs_init(struct dentry *root)
{
}
#endif /* CONFIG_DEBUG_FS */
