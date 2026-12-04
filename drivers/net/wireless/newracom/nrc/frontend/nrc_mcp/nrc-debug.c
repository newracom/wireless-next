// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC MCP Debug Implementation
 */

/* Linux kernel headers */
#include <linux/atomic.h>
#include <linux/debugfs.h>
#include <linux/etherdevice.h>
#include <linux/hashtable.h>
#include <linux/jiffies.h>
#include <linux/math64.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"
#include "mcp.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-wim-types.h"

/* Local module headers */
#include "nrc-hal-core-interface.h"
#include "nrc-mcp-init.h"
#include "nrc-netlink-driver.h"
#include "nrc-debug.h"

/* Debug device for this layer; level and mask are module parameters in nrc-mcp-params.c */
struct device *nrc_debug_dev;

/* MCP traffic counters - transport-level only (HIF subtype / netlink channel),
 * payload contents are never inspected.
 */
struct mcp_traffic_counters {
	atomic64_t tx_frames, tx_bytes;
	atomic64_t tx_control_frames, tx_control_bytes;
	atomic64_t tx_data_frames, tx_data_bytes;
	atomic64_t tx_protocol_frames, tx_protocol_bytes;
	atomic64_t rx_frames, rx_bytes;
	atomic64_t rx_control_frames, rx_control_bytes;
	atomic64_t rx_event_frames, rx_event_bytes;
	atomic64_t rx_protocol_frames, rx_protocol_bytes;
	atomic64_t rx_protocol_event_frames, rx_protocol_event_bytes;
};

static struct mcp_traffic_counters mcp_traffic;

void nrc_mcp_traffic_count_tx_frame(int subtype, u32 len)
{
	atomic64_inc(&mcp_traffic.tx_frames);
	atomic64_add(len, &mcp_traffic.tx_bytes);

	switch (subtype) {
	case HIF_FRAME_SUB_MCP_DATA:
		atomic64_inc(&mcp_traffic.tx_data_frames);
		atomic64_add(len, &mcp_traffic.tx_data_bytes);
		break;
	case HIF_FRAME_SUB_MCP_PROTOCOL:
		atomic64_inc(&mcp_traffic.tx_protocol_frames);
		atomic64_add(len, &mcp_traffic.tx_protocol_bytes);
		break;
	default:
		break;
	}
}

void nrc_mcp_traffic_count_tx_wim(u32 len)
{
	atomic64_inc(&mcp_traffic.tx_frames);
	atomic64_add(len, &mcp_traffic.tx_bytes);
	atomic64_inc(&mcp_traffic.tx_control_frames);
	atomic64_add(len, &mcp_traffic.tx_control_bytes);
}

void nrc_mcp_traffic_count_rx(int chan_id, u32 len)
{
	atomic64_t *frames, *bytes;

	switch (chan_id) {
	case CHAN_ID_CONTROL_F2H:
		frames = &mcp_traffic.rx_control_frames;
		bytes = &mcp_traffic.rx_control_bytes;
		break;
	case CHAN_ID_EVENT:
		frames = &mcp_traffic.rx_event_frames;
		bytes = &mcp_traffic.rx_event_bytes;
		break;
	case CHAN_ID_PROTOCOL_F2H:
		frames = &mcp_traffic.rx_protocol_frames;
		bytes = &mcp_traffic.rx_protocol_bytes;
		break;
	case CHAN_ID_PROTOCOL_EVENT:
		frames = &mcp_traffic.rx_protocol_event_frames;
		bytes = &mcp_traffic.rx_protocol_event_bytes;
		break;
	default:
		/* Driver-local channels (D2H/HEALTH) are not RF traffic */
		return;
	}

	atomic64_inc(&mcp_traffic.rx_frames);
	atomic64_add(len, &mcp_traffic.rx_bytes);
	atomic64_inc(frames);
	atomic64_add(len, bytes);
}

/* MCP per-MAC RX station table
 * One entry per source MAC heard on the MCP RX path. Only PHY/transport
 * metadata the stack observes on its own is stored - payload contents are
 * never inspected. Capped with LRU eviction to bound memory on large
 * deployments (thousands of tags).
 */
#define MCP_STA_HASH_BITS	10
#define MCP_STA_MAX		4096

struct mcp_sta_entry {
	struct hlist_node hnode;
	struct list_head lru;
	u8 addr[ETH_ALEN];
	unsigned long first_seen;	/* jiffies */
	unsigned long last_seen;	/* jiffies */
	unsigned long last_slot;	/* jiffies, valid only if saw_slot */
	bool saw_slot;			/* answered in its scheduled slot */
	s16 rssi_ewma_q4;		/* rssi << 4, EWMA alpha = 1/8 */
	s8 rssi_last, rssi_min, rssi_max;
	s8 snr_last;
	u8 mcs, bw;
	u64 rx_frames, rx_bytes;
	u64 slot_frames;		/* slots the station answered in */
};

static DEFINE_HASHTABLE(mcp_sta_ht, MCP_STA_HASH_BITS);
static LIST_HEAD(mcp_sta_lru);		/* most recent first */
static unsigned int mcp_sta_count;
static DEFINE_SPINLOCK(mcp_sta_lock);

static struct mcp_sta_entry *mcp_sta_find(const u8 *addr)
{
	struct mcp_sta_entry *e;
	u64 key = ether_addr_to_u64(addr);

	hash_for_each_possible(mcp_sta_ht, e, hnode, key) {
		if (ether_addr_equal(e->addr, addr))
			return e;
	}
	return NULL;
}

/* Find or create the entry for @addr and fold @rssi into its statistics.
 * Called with mcp_sta_lock held; returns NULL only if allocation failed.
 */
static struct mcp_sta_entry *mcp_sta_touch(const u8 *addr, s8 rssi)
{
	struct mcp_sta_entry *e;

	e = mcp_sta_find(addr);
	if (!e) {
		if (mcp_sta_count >= MCP_STA_MAX) {
			/* Evict the least recently heard entry */
			e = list_last_entry(&mcp_sta_lru,
					    struct mcp_sta_entry, lru);
			hash_del(&e->hnode);
			list_del(&e->lru);
		} else {
			e = kzalloc(sizeof(*e), GFP_ATOMIC);
			if (!e)
				return NULL;
			mcp_sta_count++;
		}
		memset(e, 0, sizeof(*e));
		ether_addr_copy(e->addr, addr);
		e->first_seen = jiffies;
		e->rssi_ewma_q4 = (s16)rssi << 4;
		e->rssi_min = rssi;
		e->rssi_max = rssi;
		hash_add(mcp_sta_ht, &e->hnode, ether_addr_to_u64(addr));
	} else {
		list_del(&e->lru);
		e->rssi_ewma_q4 += (((s16)rssi << 4) - e->rssi_ewma_q4) >> 3;
		if (rssi < e->rssi_min)
			e->rssi_min = rssi;
		if (rssi > e->rssi_max)
			e->rssi_max = rssi;
	}

	e->last_seen = jiffies;
	e->rssi_last = rssi;
	list_add(&e->lru, &mcp_sta_lru);

	return e;
}

void nrc_mcp_sta_rx_update(const u8 *addr, s8 rssi, s8 snr, u8 mcs, u8 bw,
			   u32 len)
{
	struct mcp_sta_entry *e;
	unsigned long flags;

	spin_lock_irqsave(&mcp_sta_lock, flags);
	e = mcp_sta_touch(addr, rssi);
	if (e) {
		e->snr_last = snr;
		e->mcs = mcs;
		e->bw = bw;
		e->rx_frames++;
		e->rx_bytes += len;
	}
	spin_unlock_irqrestore(&mcp_sta_lock, flags);
}

/* One station the firmware just served in its slot: @answered is false when
 * the slot came and went without the station transmitting. MCS and SNR are
 * not part of this - the RX path is where those come from.
 */
static void nrc_mcp_sta_slot_update(const u8 *addr, s8 rssi, bool answered)
{
	struct mcp_sta_entry *e;
	unsigned long flags;

	/* A slot the station did not answer in says nothing about it being
	 * there, so it is not evidence and does not create an entry. */
	if (!answered)
		return;

	spin_lock_irqsave(&mcp_sta_lock, flags);
	e = mcp_sta_touch(addr, rssi);
	if (e) {
		e->last_slot = jiffies;
		e->saw_slot = true;
		e->slot_frames++;
	}
	spin_unlock_irqrestore(&mcp_sta_lock, flags);
}

void nrc_mcp_slot_presence(const void *tlv, unsigned int len)
{
	const struct nrc_tlv_hdr *hdr = tlv;
	const struct nrc_mcp_slot_event *ev;
	unsigned int i, avail;

	if (len < sizeof(*hdr) + sizeof(*ev))
		return;
	ev = (const void *)(hdr + 1);
	avail = len - sizeof(*hdr) - sizeof(*ev);

	for (i = 0; i < ev->n_entry; i++) {
		const struct nrc_mcp_slot_entry *e = &ev->entry[i];

		if ((i + 1) * sizeof(*e) > avail)
			break;
		nrc_mcp_sta_slot_update(e->addr, e->rssi, e->answered);
	}
}

static void mcp_sta_table_flush(void)
{
	struct mcp_sta_entry *e;
	struct hlist_node *tmp;
	unsigned long flags;
	int bkt;

	spin_lock_irqsave(&mcp_sta_lock, flags);
	hash_for_each_safe(mcp_sta_ht, bkt, tmp, e, hnode) {
		hash_del(&e->hnode);
		list_del(&e->lru);
		kfree(e);
	}
	mcp_sta_count = 0;
	spin_unlock_irqrestore(&mcp_sta_lock, flags);
}

#ifdef CONFIG_DEBUG_FS
/* MCP debugfs root directory */
static struct dentry *mcp_debugfs_root;

static int nrc_mcp_stations_show(struct seq_file *m, void *v)
{
	struct mcp_sta_entry *e;
	unsigned long flags;
	unsigned long now = jiffies;

	/* slot_ms: when the station last answered in its scheduled slot, -1 if
	 * we have never seen it do so. A running station talks in its slot, so
	 * this is the evidence for calling it active; without it the station
	 * was merely heard, and callers report no state rather than guess. */
	seq_puts(m, "# mac age_ms first_ms slot_ms rssi rssi_avg rssi_min rssi_max snr mcs bw rx_frames rx_bytes slot_frames\n");

	spin_lock_irqsave(&mcp_sta_lock, flags);
	list_for_each_entry(e, &mcp_sta_lru, lru) {
		seq_printf(m, "%pM %u %u %d %d %d %d %d %d %u %u %llu %llu %llu\n",
			   e->addr,
			   jiffies_to_msecs(now - e->last_seen),
			   jiffies_to_msecs(now - e->first_seen),
			   e->saw_slot ?
				(int)jiffies_to_msecs(now - e->last_slot) : -1,
			   e->rssi_last, e->rssi_ewma_q4 >> 4,
			   e->rssi_min, e->rssi_max,
			   e->snr_last, e->mcs, e->bw,
			   (unsigned long long)e->rx_frames,
			   (unsigned long long)e->rx_bytes,
			   (unsigned long long)e->slot_frames);
	}
	spin_unlock_irqrestore(&mcp_sta_lock, flags);

	return 0;
}

static int nrc_mcp_stations_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_mcp_stations_show, inode->i_private);
}

static const struct file_operations nrc_mcp_stations_fops = {
	.owner = THIS_MODULE,
	.open = nrc_mcp_stations_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int nrc_mcp_stations_reset_write(void *data, u64 val)
{
	mcp_sta_table_flush();
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_mcp_stations_reset_fops, NULL,
			nrc_mcp_stations_reset_write, "%llu\n");

static int nrc_mcp_traffic_show(struct seq_file *m, void *v)
{
#define TRAFFIC_LINE(name) \
	seq_printf(m, #name " %llu\n", \
		   (unsigned long long)atomic64_read(&mcp_traffic.name))
	TRAFFIC_LINE(tx_frames);
	TRAFFIC_LINE(tx_bytes);
	TRAFFIC_LINE(tx_control_frames);
	TRAFFIC_LINE(tx_control_bytes);
	TRAFFIC_LINE(tx_data_frames);
	TRAFFIC_LINE(tx_data_bytes);
	TRAFFIC_LINE(tx_protocol_frames);
	TRAFFIC_LINE(tx_protocol_bytes);
	TRAFFIC_LINE(rx_frames);
	TRAFFIC_LINE(rx_bytes);
	TRAFFIC_LINE(rx_control_frames);
	TRAFFIC_LINE(rx_control_bytes);
	TRAFFIC_LINE(rx_event_frames);
	TRAFFIC_LINE(rx_event_bytes);
	TRAFFIC_LINE(rx_protocol_frames);
	TRAFFIC_LINE(rx_protocol_bytes);
	TRAFFIC_LINE(rx_protocol_event_frames);
	TRAFFIC_LINE(rx_protocol_event_bytes);
#undef TRAFFIC_LINE
	return 0;
}

static int nrc_mcp_traffic_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_mcp_traffic_show, inode->i_private);
}

static const struct file_operations nrc_mcp_traffic_fops = {
	.owner = THIS_MODULE,
	.open = nrc_mcp_traffic_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

/* Note: Common debugfs entries (nrc_credit, nrc_debug, nrc_cspi, nrc_reset, nrc_restart)
 * have been moved to nrc_core module at nrc/<dev>/core/
 * to avoid duplication between WLAN and MCP frontends.
 */

/* MCP module-specific debug mask control */
static int nrc_mcp_debugfs_debug_read(void *data, u64 *val)
{
	*val = nrc_debug_mask;
	return 0;
}

static int nrc_mcp_debugfs_debug_write(void *data, u64 val)
{
	nrc_debug_mask = val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_mcp_debugfs_debug_fops,
			nrc_mcp_debugfs_debug_read,
			nrc_mcp_debugfs_debug_write, "%llu\n");

/* MCP module-specific debug level control */
static int nrc_mcp_debugfs_level_read(void *data, u64 *val)
{
	*val = nrc_debug_level;
	return 0;
}

static int nrc_mcp_debugfs_level_write(void *data, u64 val)
{
	if (val < NRC_DBG_LEVEL_MAX)
		nrc_debug_level = (enum NRC_DEBUG_LEVEL)val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_mcp_debugfs_level_fops,
			nrc_mcp_debugfs_level_read,
			nrc_mcp_debugfs_level_write, "%llu\n");
#endif /* CONFIG_DEBUG_FS */

/**
 * nrc_mcp_init_debugfs - Initialize MCP debugfs interface
 * @mcp: MCP device structure
 *
 * Note: Common debugfs entries (nrc_credit, nrc_debug, nrc_cspi, nrc_reset, nrc_restart)
 * are now centralized in nrc_core module at nrc/<dev>/core/
 * This avoids duplication between WLAN and MCP frontends.
 *
 * MCP-specific debugfs entries (if any) would be created here.
 */
void nrc_mcp_init_debugfs(struct mcp_priv *mcp)
{
#ifdef CONFIG_DEBUG_FS
	if (!mcp) {
		ERR("Invalid MCP device for debugfs");
		return;
	}

	/* nrc/<dev>/mcp/ */
	mcp_debugfs_root = debugfs_create_dir("mcp", mcp->hdev->debugfs);

	/* MCP module-specific debug mask and level */
	debugfs_create_file("debug_mask", 0600, mcp_debugfs_root, mcp,
			    &nrc_mcp_debugfs_debug_fops);
	debugfs_create_file("debug_level", 0600, mcp_debugfs_root, mcp,
			    &nrc_mcp_debugfs_level_fops);

	/* Transport-level traffic counters (bytes/frames per channel) */
	debugfs_create_file("traffic", 0444, mcp_debugfs_root, mcp,
			    &nrc_mcp_traffic_fops);

	/* Per-MAC RX station table (PHY/transport metadata only) */
	debugfs_create_file("stations", 0444, mcp_debugfs_root, mcp,
			    &nrc_mcp_stations_fops);
	debugfs_create_file("stations_reset", 0200, mcp_debugfs_root, mcp,
			    &nrc_mcp_stations_reset_fops);
#endif
}

/**
 * nrc_mcp_exit_debugfs - Cleanup MCP debugfs interface
 * @mcp: MCP device structure
 *
 * Removes all MCP debugfs entries.
 */
void nrc_mcp_exit_debugfs(struct mcp_priv *mcp)
{
#ifdef CONFIG_DEBUG_FS
	debugfs_remove(mcp_debugfs_root);
	mcp_debugfs_root = NULL;
#endif
	mcp_sta_table_flush();
}