// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN Debug Implementation
 */

/* Linux kernel headers */
#include <linux/debugfs.h>
#include <linux/math64.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc-wim-wlan.h"
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-wim-types.h"

/* Local module headers */
#include "nrc-mac80211.h"
#include "nrc-mac80211-twt.h"
#include "nrc-s1g.h"

#include "nrc-hal-core-interface.h"
#include "nrc-stats.h"
#include "nrc-debug.h"
#include "nrc-ps.h"
#include "nrc-trx-stats.h"

/* Debug device for this layer; level and mask are module parameters in nrc-wlan-params.c */
struct device *nrc_debug_dev;

/* Note: Common debugfs entries moved to nrc_core module:
 *   - nrc_credit, nrc_debug, nrc_cspi, nrc_hif, nrc_reset
 */

/* Debugfs */

#ifdef CONFIG_DEBUG_FS
/* Restart device - Frontend initiated for safety */
static int nrc_debugfs_restart_device_read(void *data, u64 *val)
{
	*val = 0;
	return 0;
}

static int nrc_debugfs_restart_device_write(void *data, u64 val)
{
	struct nrc *nw = (struct nrc *)data;

	if (!nw)
		return -EINVAL;

	return nrc_nw_restart_wlan(nw);
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_restart_device_fops,
			nrc_debugfs_restart_device_read,
			nrc_debugfs_restart_device_write, "%llu\n");

/* WLAN module-specific debug mask control */
static int nrc_wlan_debugfs_debug_read(void *data, u64 *val)
{
	*val = nrc_debug_mask;
	return 0;
}

static int nrc_wlan_debugfs_debug_write(void *data, u64 val)
{
	nrc_debug_mask = val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_wlan_debugfs_debug_fops,
			nrc_wlan_debugfs_debug_read,
			nrc_wlan_debugfs_debug_write, "%llu\n");

/* WLAN module-specific debug level control */
static int nrc_wlan_debugfs_level_read(void *data, u64 *val)
{
	*val = nrc_debug_level;
	return 0;
}

static int nrc_wlan_debugfs_level_write(void *data, u64 val)
{
	if (val < NRC_DBG_LEVEL_MAX)
		nrc_debug_level = (enum NRC_DEBUG_LEVEL)val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_wlan_debugfs_level_fops,
			nrc_wlan_debugfs_level_read,
			nrc_wlan_debugfs_level_write, "%llu\n");

static int nrc_debugfs_wakeup_device_read(void *data, u64 *val)
{
	*val = 0;
	return 0;
}

static int nrc_debugfs_wakeup_device_write(void *data, u64 val)
{
	struct nrc *nw = (struct nrc *)data;

	nrc_ps_set_mode(nw, NRC_PS_NONE, val, NULL,
			NRC_PS_REASON_USER_DEBUG_WAKE);

	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_wakeup_device,
			nrc_debugfs_wakeup_device_read,
			nrc_debugfs_wakeup_device_write, "%llu\n");

static int nrc_debugfs_sleep_device_read(void *data, u64 *val)
{
	*val = 0;
	return 0;
}

static int nrc_debugfs_sleep_device_write(void *data, u64 val)
{
	struct nrc *nw = (struct nrc *)data;

	nrc_ps_set_mode(nw, NRC_PS_DEEPSLEEP_NONTIM, val, NULL,
			NRC_PS_REASON_USER_DEBUG_SLEEP);

	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_sleep_device, nrc_debugfs_sleep_device_read,
			nrc_debugfs_sleep_device_write, "%llu\n");

/* Note: nrc_reset and nrc_restart moved to nrc_core module */

static int nrc_debugfs_beacon_updated_read(void *data, u64 *val)
{
	struct nrc *nw = (struct nrc *)data;
	*val = nw->debug->g_nrc_beacon_updated; //nrc_get_beacon_updated();
	return 0;
}

static int nrc_debugfs_beacon_updated_write(void *data, u64 val)
{
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_beacon_updated,
			nrc_debugfs_beacon_updated_read,
			nrc_debugfs_beacon_updated_write, "%lld\n");

/* WLAN Interface Information */
static int nrc_debugfs_wlan_info_show(struct seq_file *s, void *unused)
{
	struct nrc *nw = s->private;
	struct ieee80211_vif *vif;
	int i;
	const char *iftype_str = "UNKNOWN";

	if (!nw) {
		seq_printf(s, "ERROR: Invalid device\n");
		return 0;
	}

	seq_printf(s, "=== WLAN Interface Information ===\n\n");

	/* Iterate through all VIFs */
	for (i = 0; i < NR_NRC_VIF; i++) {
		vif = nw->vif[i];
		if (!vif)
			continue;

		/* Get interface type string */
		switch (vif->type) {
		case NL80211_IFTYPE_STATION:
			iftype_str = "STATION";
			break;
		case NL80211_IFTYPE_AP:
			iftype_str = "AP";
			break;
		case NL80211_IFTYPE_ADHOC:
			iftype_str = "ADHOC";
			break;
		case NL80211_IFTYPE_MESH_POINT:
			iftype_str = "MESH_POINT";
			break;
		default:
			iftype_str = "UNKNOWN";
			break;
		}

		seq_printf(s, "Interface %d:\n", i);
		seq_printf(s, "  Mode: %s\n", iftype_str);
		seq_printf(s, "  MAC Address: %pM\n", vif->addr);

		/* Channel information */
#if KERNEL_VERSION(6, 9, 0) <= LINUX_VERSION_CODE
		if (vif->bss_conf.chanreq.oper.chan) {
			int hw_value =
				vif->bss_conf.chanreq.oper.chan->hw_value;
			int center_freq =
				vif->bss_conf.chanreq.oper.chan->center_freq;

			/* 2.4GHz/5GHz channel information */
			seq_printf(s, "  2.4/5GHz Channel: %d\n", hw_value);
			seq_printf(s, "  2.4/5GHz Center Frequency: %d MHz\n",
				   center_freq);
			seq_printf(s, "  Channel Width: ");
			switch (vif->bss_conf.chanreq.oper.width) {
#else
		if (vif->bss_conf.chandef.chan) {
			int hw_value = vif->bss_conf.chandef.chan->hw_value;
			int center_freq =
				vif->bss_conf.chandef.chan->center_freq;

			/* 2.4GHz/5GHz channel information */
			seq_printf(s, "  2.4/5GHz Channel: %d\n", hw_value);
			seq_printf(s, "  2.4/5GHz Center Frequency: %d MHz\n",
				   center_freq);
			seq_printf(s, "  Channel Width: ");
			switch (vif->bss_conf.chandef.width) {
#endif
			case NL80211_CHAN_WIDTH_20:
				seq_printf(s, "20 MHz\n");
				break;
			case NL80211_CHAN_WIDTH_40:
				seq_printf(s, "40 MHz\n");
				break;
			case NL80211_CHAN_WIDTH_80:
				seq_printf(s, "80 MHz\n");
				break;
			case NL80211_CHAN_WIDTH_160:
				seq_printf(s, "160 MHz\n");
				break;
			default:
				seq_printf(s, "Unknown\n");
				break;
			}

		} else {
			seq_printf(s, "  Channel: Not configured\n");
		}

		/* Connection status for STA mode */
		if (vif->type == NL80211_IFTYPE_STATION) {
#ifdef NRC_USE_VIF_CFG
			seq_printf(s, "  Associated: %s\n",
				   vif->cfg.assoc ? "Yes" : "No");
			if (vif->cfg.assoc) {
#else
			seq_printf(s, "  Associated: %s\n",
				   vif->bss_conf.assoc ? "Yes" : "No");
			if (vif->bss_conf.assoc) {
#endif
				seq_printf(s, "  BSSID: %pM\n",
					   vif->bss_conf.bssid);
			}
		}

		/* AP mode information */
		if (vif->type == NL80211_IFTYPE_AP) {
			seq_printf(s, "  Beacon Interval: %d\n",
				   vif->bss_conf.beacon_int);
			seq_printf(s, "  DTIM Period: %d\n",
				   vif->bss_conf.dtim_period);
		}

		seq_printf(s, "\n");
	}

	return 0;
}

static int nrc_debugfs_wlan_info_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_debugfs_wlan_info_show, inode->i_private);
}

static const struct file_operations nrc_debugfs_wlan_info_fops = {
	.owner = THIS_MODULE,
	.open = nrc_debugfs_wlan_info_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

/* Per-station modulation, recorded on the RX path from the S1G SIG. There is
 * no other host-side source: the driver reports transmits without filling
 * status.rates[], so mac80211 (and `iw`) have no MCS to show.
 */
static int nrc_debugfs_sta_rate_show(struct seq_file *s, void *data)
{
	return nrc_stats_rate_dump(s);
}

static int nrc_debugfs_sta_rate_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_debugfs_sta_rate_show, inode->i_private);
}

static const struct file_operations nrc_debugfs_sta_rate_fops = {
	.owner = THIS_MODULE,
	.open = nrc_debugfs_sta_rate_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int nrc_debugfs_expected_tput_read(void *data, u64 *val)
{
	nrc_stats_fetch_tx_stats();
	*val = nrc_stats_calc_metric();
	return 0;
}

static int nrc_debugfs_expected_tput_write(void *data, u64 val)
{
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_expected_tput,
			nrc_debugfs_expected_tput_read,
			nrc_debugfs_expected_tput_write, "%llu\n");

static int nrc_debugfs_channel_map_show(struct seq_file *s, void *unused)
{
	const struct bd_supp_param *supp;
	struct nrc *nw = s->private;
	uint8_t active_ch = 0;
	int i;

	if (!nw || !nw->hw)
		return -EINVAL;

	supp = nrc_s1g_get_supp_ch_list();
	if (!supp) {
		seq_puts(s, "S1G proxy channel list not available\n");
		return 0;
	}

	/* Find active S1G channel: match proxy frequency to current map */
	if (nw->hw->conf.chandef.chan) {
		u32 center_freq = nw->hw->conf.chandef.chan->center_freq;

		for (i = 0; i < supp->num_ch; i++) {
			if (supp->nons1g_ch_freq[i] == center_freq) {
				active_ch = supp->s1g_ch_index[i];
				break;
			}
		}
	}

	seq_puts(s, "S1G Channel Map\n");
	seq_puts(s, "-----------------------------------\n");
	seq_printf(s, "  %-8s  %-12s  %s\n", "S1G-CH", "S1G(MHz)", "Status");
	seq_puts(s, "-----------------------------------\n");

	for (i = 0; i < supp->num_ch; i++) {
		bool active = (active_ch && active_ch == supp->s1g_ch_index[i]);
		uint16_t freq = supp->s1g_ch_freq[i];

		seq_printf(s, "  %-8u  %u.%u%*s  %s\n", supp->s1g_ch_index[i],
			   freq / 10, freq % 10, freq % 10 ? 9 : 10, "",
			   active ? "<-- active" : "");
	}

	seq_puts(s, "-----------------------------------\n");
	if (active_ch) {
		int idx = -1;
		const char *bw_str = "?";

		/* Find the proxy-map entry for the active S1G channel */
		for (i = 0; i < supp->num_ch; i++) {
			if (supp->s1g_ch_index[i] == active_ch) {
				idx = i;
				break;
			}
		}
		if (idx >= 0) {
			uint16_t freq = supp->s1g_ch_freq[idx];
			switch (nw->hw->conf.chandef.width) {
			case NL80211_CHAN_WIDTH_1:
				bw_str = "1 MHz";
				break;
			case NL80211_CHAN_WIDTH_2:
				bw_str = "2 MHz";
				break;
			case NL80211_CHAN_WIDTH_4:
				bw_str = "4 MHz";
				break;
			case NL80211_CHAN_WIDTH_8:
				bw_str = "8 MHz";
				break;
			case NL80211_CHAN_WIDTH_16:
				bw_str = "16 MHz";
				break;
			default:
				break;
			}
			seq_printf(s,
				   "Active: S1G ch %u  (%u.%u MHz)  BW: %s\n",
				   active_ch, freq / 10, freq % 10, bw_str);
		} else {
			seq_printf(s, "Active: S1G ch %u  BW: %s\n", active_ch,
				   bw_str);
		}
	} else {
		seq_puts(s, "Active: no channel configured\n");
	}

	return 0;
}

static int nrc_debugfs_channel_map_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_debugfs_channel_map_show,
			   inode->i_private);
}

static const struct file_operations nrc_debugfs_channel_map_fops = {
	.owner = THIS_MODULE,
	.open = nrc_debugfs_channel_map_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

/* fw_ping: KEEP_ALIVE round trip (us) for nrc_health_mon without nrc-mcp.
 * EAGAIN: target not awake (never woken), EBUSY: driver not running. */
#define NRC_FW_PING_TIMEOUT_MS 3000
static DEFINE_MUTEX(nrc_fw_ping_mtx);

static int nrc_debugfs_fw_ping_read(void *data, u64 *val)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	ktime_t t0;
	int ret = 0;

	if (!hdev)
		return -EBUSY;

	mutex_lock(&nrc_fw_ping_mtx);
	/* Held first: dynamic PS sends no SET_PS while the answer is pending */
	atomic_inc(&hdev->wim_waiting);
	if (!NRC_PS_IS_AWAKE(hdev)) {
		ret = -EAGAIN;
		goto out;
	}
	if (!NRC_DRV_IS_RUNNING(hdev)) {
		ret = -EBUSY;
		goto out;
	}

	reinit_completion(&hdev->keep_alive);
	t0 = ktime_get();
	if (nrc_hal_ops_wim_send_cmd(WIM_CMD_KEEP_ALIVE, GFP_KERNEL) < 0)
		ret = -EIO;
	else if (!wait_for_completion_timeout(&hdev->keep_alive,
				msecs_to_jiffies(NRC_FW_PING_TIMEOUT_MS)))
		ret = -ETIMEDOUT;
	else
		*val = ktime_us_delta(ktime_get(), t0);
out:
	atomic_dec(&hdev->wim_waiting);
	mutex_unlock(&nrc_fw_ping_mtx);
	return ret;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_fw_ping, nrc_debugfs_fw_ping_read, NULL,
			"%llu\n");

/* fw_wdt: firmware watchdog reboots counted by nrc_core */
static int nrc_debugfs_fw_wdt_read(void *data, u64 *val)
{
	struct nrc_trx_stats_snap snap;

	nrc_trx_stats_snapshot(&snap);
	*val = snap.fw_wdt;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_debugfs_fw_wdt, nrc_debugfs_fw_wdt_read, NULL,
			"%llu\n");

static struct dentry *twt_debugfs_root;

/* sta_csa: a station's switch in progress, one line per interface:
 * "<ifname> freq=<MHz> count=<n> beacon_int=<TU> age_ms=<ms>" (core/relay.py) */
static int nrc_debugfs_sta_csa_show(struct seq_file *s, void *data)
{
	struct nrc *nw = s->private;
	struct nrc_sta_csa c;
	struct wireless_dev *wdev;
	int i;

	for (i = 0; i < NR_NRC_VIF; i++) {
		if (!nw->vif[i] || !nrc_sta_csa_get(nw, i, &c))
			continue;
		wdev = ieee80211_vif_to_wdev(nw->vif[i]);
		seq_printf(s, "%s freq=%u count=%u beacon_int=%u age_ms=%u\n",
			   (wdev && wdev->netdev) ? wdev->netdev->name : "?",
			   c.freq, c.count, c.beacon_int,
			   jiffies_to_msecs(jiffies - c.at));
	}
	return 0;
}

static int nrc_debugfs_sta_csa_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_debugfs_sta_csa_show, inode->i_private);
}

static const struct file_operations nrc_debugfs_sta_csa_fops = {
	.owner = THIS_MODULE,
	.open = nrc_debugfs_sta_csa_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

/* rx_drops: one "name value" line per frontend drop counter (read-only) */
static int nrc_debugfs_rx_drops_show(struct seq_file *s, void *data)
{
	struct nrc *nw = s->private;

	seq_printf(s, "rx_short %d\n", atomic_read(&nw->drops.rx_short));
	seq_printf(s, "twt_ie_short %d\n", atomic_read(&nw->drops.twt_ie_short));
	seq_printf(s, "rx_handler %d\n", atomic_read(&nw->drops.rx_handler));
	seq_printf(s, "wim_tlv_drop %d (module-global: all devices, since module load)\n",
		   atomic_read(&nrc_wlan_wim_tlv_drop));
	return 0;
}

static int nrc_debugfs_rx_drops_open(struct inode *inode, struct file *file)
{
	return single_open(file, nrc_debugfs_rx_drops_show, inode->i_private);
}

static const struct file_operations nrc_debugfs_rx_drops = {
	.open		= nrc_debugfs_rx_drops_open,
	.read		= seq_read,
	.llseek		= seq_lseek,
	.release	= single_release,
};

void nrc_init_debugfs(struct nrc *nw)
{
#define nrc_debugfs_create_file(name, fops) \
	debugfs_create_file(name, 0600, nw->debugfs, nw, fops)

	char target[100];

	nw->debugfs = nw->hw->wiphy->debugfsdir;

	/* ieee80211/<phy>/nrc -> the backend's nrc/<dev>/ (spi, core, mcp) */
	if (snprintf(target, sizeof(target), "../../%pd2", nw->hdev->debugfs) <
	    sizeof(target))
		debugfs_create_symlink("nrc", nw->debugfs, target);

	/* WLAN module-specific debug mask and level */
	nrc_debugfs_create_file("debug_mask", &nrc_wlan_debugfs_debug_fops);
	nrc_debugfs_create_file("debug_level", &nrc_wlan_debugfs_level_fops);

	/*
	 * Device manipulation controls: debug/test only, so they are not
	 * created in production builds. Diagnostic and read-only entries
	 * below stay available for field support.
	 */
	if (IS_ENABLED(CONFIG_NRC7394_DEBUG)) {
		/* Network restart (WLAN initiated) */
		nrc_debugfs_create_file("restart",
					&nrc_debugfs_restart_device_fops);
		nrc_debugfs_create_file("wakeup", &nrc_debugfs_wakeup_device);
		nrc_debugfs_create_file("sleep", &nrc_debugfs_sleep_device);
		/* STA beacon loss: beacon intervals, from the next association */
		debugfs_create_u32("beacon_loss_count", 0600, nw->debugfs,
				   &nw->beacon_loss_count);
	}

	/* WLAN-specific debugfs entries */
	debugfs_create_file("sta_csa", 0444, nw->debugfs, nw,
			    &nrc_debugfs_sta_csa_fops);
	debugfs_create_file("fw_ping", 0444, nw->debugfs, nw,
			    &nrc_debugfs_fw_ping);
	debugfs_create_file("fw_wdt", 0444, nw->debugfs, nw,
			    &nrc_debugfs_fw_wdt);
	/* Counters are read-only: not through nrc_debugfs_create_file (0600) */
	debugfs_create_file("rx_drops", 0444, nw->debugfs, nw, &nrc_debugfs_rx_drops);
	nrc_debugfs_create_file("beacon_updated", &nrc_debugfs_beacon_updated);
	nrc_debugfs_create_file("expected_tput", &nrc_debugfs_expected_tput);
	debugfs_create_file("info", 0400, nw->debugfs, nw,
			    &nrc_debugfs_wlan_info_fops);
	debugfs_create_file("sta_rate", 0444, nw->debugfs, nw,
			    &nrc_debugfs_sta_rate_fops);

	/* BD channel map: S1G channel index -> NonS1G proxy freq, with active channel marker */
	debugfs_create_file("channel_map", 0400, nw->debugfs, nw,
			    &nrc_debugfs_channel_map_fops);

	twt_debugfs_root = debugfs_create_dir("twt", nw->debugfs);
	nrc_mac_twt_debugfs_init(twt_debugfs_root, nw);
}

void nrc_exit_debugfs(struct nrc *nw)
{
	/* time_info_array is now managed by nrc_core module */
}
#endif /* CONFIG_DEBUG_FS */
