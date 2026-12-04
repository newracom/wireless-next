// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/device.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers */
#include "nrc-stats.h"
#include "nrc-radiotap.h"
#include "nrc-wim-types.h"
#include "nrc-hal-core-interface.h"
#include "nrc-wlan-ext.h"

//#define TRACE printk("%s %d\n", __func__, __LINE__)

struct moving_average {
	int size;
	int count;
	int min;
	int max;
	int index;
	bool early;
	int (*compute)(void *arr_t, int index, int count, bool early);
	uint8_t arr[];
};

static struct stats_channel_noise channel_noise_info[MAX_CHANNEL_NUM];
static uint8_t state_channel_num = 0;

static spinlock_t state_lock;
static struct list_head state_head;

static struct moving_average *
moving_average_init(int size, int count,
		    int (*compute)(void *arr, int index, int count, bool early))
{
	struct moving_average *ma;

	ma = kmalloc(sizeof(*ma) + size * count, GFP_ATOMIC);
	if (!ma)
		return NULL;

	memset(ma, 0, sizeof(*ma) + size * count);

	ma->size = size;
	ma->count = count;
	ma->compute = compute;
	ma->early = 1;

	return ma;
}

static void moving_average_update(struct moving_average *ma, void *arg)
{
	int index, size;
	uint8_t *p;

	if (!ma || !arg)
		return;

	index = ma->index;
	size = ma->size;
	p = ma->arr;

	p += index * size;
	memcpy(p, arg, size);

	index++;
	if (ma->early && index >= ma->count)
		ma->early = 0;

	ma->index = index % ma->count;
}

static int moving_average_compute(struct moving_average *ma)
{
	if (!ma || !ma->compute) {
		ERR("moving average handle not initialized");
		return 0;
	}
	return ma->compute(ma->arr, ma->index, ma->count, ma->early);
}

static int snr_compute(void *arr_t, int index, int count, bool early)
{
	int i;
	uint8_t min = U8_MAX;
	uint8_t max = 0;
	int sum = 0;
	uint8_t *arr = arr_t;

	for (i = 0; i < (early && index > 2 ? index : count); i++) {
		uint8_t snr = arr[i];

		min = min(snr, min);
		max = max(snr, max);
		sum += snr;
	}

	/*
	 * The trimmed mean drops the min and max sample, so it needs more than
	 * two of them. Fall back to a plain average otherwise instead of
	 * dividing by zero.
	 */
	if (early) {
		if (index > 2) {
			sum -= min;
			sum -= max;
			return sum / (index - 2);
		}
		return index ? sum / index : 0;
	}

	if (count <= 2)
		return count ? sum / count : 0;

	sum -= min;
	sum -= max;

	return sum / (count - 2);
}

static int rssi_compute(void *arr_t, int index, int count, bool early)
{
	int i;
	int8_t min = S8_MAX;
	int8_t max = S8_MIN;
	int sum = 0;
	int8_t *arr = arr_t;

	for (i = 0; i < (early && index > 2 ? index : count); i++) {
		int8_t rssi = (int8_t)arr[i];

		min = min(rssi, min);
		max = max(rssi, max);
		sum += rssi;
	}

	/*
	 * The trimmed mean drops the min and max sample, so it needs more than
	 * two of them. Fall back to a plain average otherwise instead of
	 * dividing by zero.
	 */
	if (early) {
		if (index > 2) {
			sum -= min;
			sum -= max;
			return sum / (index - 2);
		}
		return index ? sum / index : 0;
	}

	if (count <= 2)
		return count ? sum / count : 0;

	sum -= min;
	sum -= max;

	return sum / (count - 2);
}

uint32_t nrc_stats_metric(uint8_t *macaddr)
{
	return nrc_stats_calc_metric();
}

static struct moving_average *nrc_stats_rssi_init2(void)
{
	const int count = 16;

	return moving_average_init(sizeof(int8_t), count, rssi_compute);
}

static struct moving_average *nrc_stats_snr_init2(void)
{
	const int count = 16;

	return moving_average_init(sizeof(uint8_t), count, snr_compute);
}

static void nrc_stats_rssi_update2(struct moving_average *h, int8_t rssi)
{
	moving_average_update(h, &rssi);
}

static void nrc_stats_snr_update2(struct moving_average *h, uint8_t snr)
{
	moving_average_update(h, &snr);
}

#define MESH_PATH_RSSI_THRESHOLD (-90)
static int mesh_rssi_threshold = MESH_PATH_RSSI_THRESHOLD;
int nrc_stats_set_mesh_rssi_threshold(int rssi)
{
	if (rssi > -10 || rssi < -120) {
		return -1;
	}

	mesh_rssi_threshold = rssi;
	return 0;
}
EXPORT_SYMBOL_IF_WLAN_EXT(nrc_stats_set_mesh_rssi_threshold);

int nrc_stats_get_mesh_rssi_threshold(void)
{
	return mesh_rssi_threshold;
}

/* Must larger than 0 and lower than STA_SLOW_THRESHOLD(6000).
 * Codel parameters get more TX delays in this condition. */
#define METRIC_DEFAULT (5000)

/* Worthless to calculate RSSI which is lower than -120 */
#define METRIC_TX_OFFSET (120)

/* Under bad air if RSSI is lower than -80.
 * Getting lower RSSI lower than -80, more lower metric. */
#define METRIC_WEIGHT_THRESHOLD (-80)

static struct nrc_tx_stats nrc_tx_stats_t = {
	0,
};

/* Rows and columns of the throughput tables in nrc_stats_calc_metric() */
#define NRC_TP_BW_NUM	3	/* 1, 2, 4 MHz */
#define NRC_TP_MCS_NUM	11	/* MCS 0-10 */

/*
 * nrc_stats_update_tx_stats - Store the FW TX rate used by
 * nrc_stats_calc_metric(). A rate outside its tables (e.g. 8 MHz) is ignored
 * and the last stored rate is kept, so the table index stays in range for
 * every caller.
 */
static void nrc_stats_update_tx_stats(struct nrc_tx_stats *tx_stats)
{
	if (tx_stats->bw >= NRC_TP_BW_NUM || tx_stats->mcs >= NRC_TP_MCS_NUM) {
		/* Once: expected throughput keeps the last stored rate */
		static bool warned;

		if (!warned) {
			warned = true;
			WARN_MAC("tx stats out of table (mcs:%u bw:%u), expected throughput not updated",
				 tx_stats->mcs, tx_stats->bw);
		}
		return;
	}
	nrc_tx_stats_t.mcs = tx_stats->mcs;
	nrc_tx_stats_t.bw = tx_stats->bw;
	nrc_tx_stats_t.gi = tx_stats->gi;
}

/* one GET_TX_STATS at a time: WIM keeps one response slot per command */
static DEFINE_MUTEX(tx_stats_mtx);

/*
 * nrc_stats_fetch_tx_stats - Ask FW for its current TX rate and store it.
 * Synchronous WIM request: may sleep. Returns 0 or a negative errno.
 */
int nrc_stats_fetch_tx_stats(void)
{
	struct sk_buff *skb_resp;
	struct wim *wim;
	struct nrc_tx_stats *tx_stats;
	int ret;

	mutex_lock(&tx_stats_mtx);
	ret = nrc_hal_ops_wim_send_cmd_sync(WIM_CMD_GET_TX_STATS,
					    WIM_RESP_TIMEOUT * 30, &skb_resp);
	if (ret)
		goto out;

	wim = (struct wim *)skb_resp->data;
	if (skb_resp->len < sizeof(*wim) + sizeof(struct wim_tlv) +
				    sizeof(*tx_stats)) {
		ERR("GET_TX_STATS response too short (%u bytes)", skb_resp->len);
		ret = -EINVAL;
	} else {
		tx_stats = (struct nrc_tx_stats *)((struct wim_tlv *)(wim + 1))->v;
		/* "mcs:" INFO line is counted by tests/10-module-smoke.sh */
		INFO("mcs:%d bw:%d gi:%d", tx_stats->mcs, tx_stats->bw,
		     tx_stats->gi);
		nrc_stats_update_tx_stats(tx_stats);
	}
	/* Track WIM response SKB free with parsed cmd/event */
	NRC_SKB_TRACK_WIM_FREE(nrc_hal_core_get_hdev(), skb_resp, wim->cmd,
			       wim->event, true, false);
out:
	mutex_unlock(&tx_stats_mtx);
	return ret;
}

static void nrc_stats_tx_stats_work(struct work_struct *work)
{
	nrc_stats_fetch_tx_stats();
}

static DECLARE_WORK(tx_stats_work, nrc_stats_tx_stats_work);
static bool tx_stats_refresh_on;
static unsigned long tx_stats_refresh_last;

#define NRC_TX_STATS_REFRESH_MS 1000

/*
 * nrc_stats_refresh_tx_stats - Non-blocking FW TX rate refresh for atomic /
 * RCU callers (mac80211 get_expected_throughput runs under rcu_read_lock in
 * mesh HWMP), at most once per NRC_TX_STATS_REFRESH_MS and only while the
 * device is started. Unbound queue: the WIM response wait (up to 3 s) must not
 * hold a per-CPU system worker.
 */
void nrc_stats_refresh_tx_stats(void)
{
	unsigned long now = jiffies;

	/* Unsigned age stays right from boot and after a long idle */
	if (!READ_ONCE(tx_stats_refresh_on) ||
	    now - READ_ONCE(tx_stats_refresh_last) <
		    msecs_to_jiffies(NRC_TX_STATS_REFRESH_MS))
		return;
	WRITE_ONCE(tx_stats_refresh_last, now);
	queue_work(system_unbound_wq, &tx_stats_work);
}

/**
 * nrc_stats_refresh_tx_stats_enable - Allow or stop the background refresh
 * @on: true at start/resume; false at stop/suspend/unregister, which also
 *	waits for a refresh in progress, so no WIM follows the call
 */
void nrc_stats_refresh_tx_stats_enable(bool on)
{
	WRITE_ONCE(tx_stats_refresh_on, on);
	if (!on)
		cancel_work_sync(&tx_stats_work);
}

uint32_t nrc_stats_calc_metric(void)
{
	uint32_t halow_tp_lgi[NRC_TP_BW_NUM][NRC_TP_MCS_NUM] = {
		//upto 64 QAM
		{300, 600, 900, 1200, 1800, 2400, 2700, 3000, 0, 0,
		 150}, //1MHz, Long Guard Interval
		{650, 1300, 1950, 2600, 3900, 5200, 5850, 6500, 0, 0,
		 0}, //2MHz, Long Guard Interval
		{1350, 2700, 4050, 5400, 8100, 10800, 12200, 13500, 0, 0,
		 0}, //4MHz, Long Guard Interval
	};

	uint32_t halow_tp_sgi[NRC_TP_BW_NUM][NRC_TP_MCS_NUM] = {
		//upto 64 QAM
		{330, 670, 1000, 1300, 2000, 2670, 3000, 3340, 0, 0,
		 170}, // 1MHz, Short Guard Interval
		{720, 1440, 2170, 2890, 4300, 5780, 6500, 7220, 0, 0,
		 0}, //2MHz, Short Guard Interval
		{1500, 3000, 4500, 6000, 9000, 12000, 13500, 15000, 0, 0, 0}
		//4MHz, Short Guard Interval

	};

	int long_guard = nrc_tx_stats_t.gi; // 0->short, 1->long
	int current_bw = nrc_tx_stats_t.bw; //0->1Mhz, 1->2Mhz, 2->4Mhz
	int current_mcs = nrc_tx_stats_t.mcs; //
	int mac_efficiency =
		50; //50%, this needs to be calculated with more testing for each mcs.

	if (long_guard) {
		return (halow_tp_lgi[current_bw][current_mcs] * mac_efficiency /
			100);
	} else {
		return (halow_tp_sgi[current_bw][current_mcs] * mac_efficiency /
			100);
	}
}

int nrc_stats_init(void)
{
	spin_lock_init(&state_lock);
	INIT_LIST_HEAD(&state_head);

	return 0;
}

void nrc_stats_deinit(void)
{
	struct stats_sta *cur, *next;

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		DBG_STATS("[deinit] %pM", cur->macaddr);
		list_del(&cur->list);
		kfree(cur->rssi);
		kfree(cur->snr);
		kfree(cur);
	}
	spin_unlock(&state_lock);

	/*
	 * Release the per-channel noise entries as well. Without this the
	 * ieee80211_channel objects allocated by
	 * nrc_stats_channel_noise_update() are leaked on every unload, since
	 * channel_noise_info[] lives in the module data section.
	 */
	nrc_stats_channel_noise_reset();
}

int nrc_stats_update(uint8_t *macaddr, int8_t snr, int8_t rssi,
		     uint8_t mcs, uint8_t bw)
{
	struct stats_sta *cur, *next;

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		if (memcmp(cur->macaddr, macaddr, 6) == 0) {
			nrc_stats_rssi_update2(cur->rssi, rssi);
			nrc_stats_snr_update2(cur->snr, snr);
			if (mcs != 0xff) {
				cur->mcs = mcs;
				cur->bw = bw;
			}
			spin_unlock(&state_lock);
			return 0;
		}
	}
	spin_unlock(&state_lock);

	return 0;
}

/* One line per station: the modulation we last heard it transmit at. Rows
 * whose station has not been heard yet are skipped rather than reported as
 * MCS 0, which would read as a real (and very poor) link.
 */
int nrc_stats_rate_dump(struct seq_file *m)
{
	struct stats_sta *cur, *next;

	seq_puts(m, "# mac mcs bw\n");
	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		if (cur->mcs == 0xff)
			continue;
		seq_printf(m, "%pM %u %u\n", cur->macaddr, cur->mcs, cur->bw);
	}
	spin_unlock(&state_lock);

	return 0;
}

int nrc_stats_add(uint8_t *macaddr, int count)
{
	struct stats_sta *sta;
	struct stats_sta *cur, *next;

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		if (memcmp(cur->macaddr, macaddr, 6) == 0) {
			DBG_STATS("[exist] %pM", cur->macaddr);
			spin_unlock(&state_lock);
			return 0;
		}
	}
	spin_unlock(&state_lock);

	sta = kmalloc(sizeof(*sta), GFP_KERNEL);
	if (!sta)
		return -1;

	INIT_LIST_HEAD(&sta->list);

	spin_lock(&state_lock);
	list_add_tail(&sta->list, &state_head);

	ether_addr_copy(sta->macaddr, macaddr);

	sta->rssi = nrc_stats_rssi_init2();
	sta->snr = nrc_stats_snr_init2();
	sta->mcs = 0xff;                 /* nothing heard from it yet */
	sta->bw = 0;

	DBG_STATS("[add] %pM", macaddr);
	spin_unlock(&state_lock);

	return 0;
}

int nrc_stats_del(uint8_t *macaddr)
{
	struct stats_sta *cur, *next;

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		if (memcmp(cur->macaddr, macaddr, 6) == 0) {
			DBG_MAC("[remove] %pM", cur->macaddr);
			list_del(&cur->list);
			kfree(cur->rssi);
			kfree(cur->snr);
			kfree(cur);
			break;
		}
	}
	spin_unlock(&state_lock);

	return 0;
}

int nrc_stats_report(struct nrc *nw, char *output, size_t output_len,
		     int index, int number)
{
	struct stats_sta *cur, *next;
	size_t len = 0;
	int i = 0;
	int start = index;
	int count = 0;

	if (!output || !output_len)
		return -1;

	len = strnlen(output, output_len);

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		if (i >= start) {
			int8_t rssi = moving_average_compute(cur->rssi);
			if (nw->hdev->chip_id == 0x7292) {
				rssi = (rssi > MAX_SHOWN_RSSI) ?
					       MAX_SHOWN_RSSI :
					       rssi;
			} else if (nw->hdev->chip_id == 0x7394) {
				if (nw->hdev->fw.use_ext_lna) {
					if (rssi >= -10)
						rssi = 0;
					else if (rssi == -11)
						rssi = 1;
					else if (rssi == -12)
						rssi = -2;
					else if (rssi == -13)
						rssi = -3;
					else if (rssi == -14)
						rssi = -6;
					else if (rssi == -15)
						rssi = -9;
					else if (rssi == -16)
						rssi = -10;
					else if (rssi == -17)
						rssi = -13;
					else if (rssi >= -22)
						rssi = rssi + (22 + rssi);
					else if (rssi < -22 && rssi > -60)
						; // do nothing
					else {
						if (rssi < -66)
							rssi += 1;
						if (rssi < -71)
							rssi += 1;
						if (rssi < -76)
							rssi += 1;
						if (rssi < -79)
							rssi += 1;
						if (rssi < -82)
							rssi += 1;
						if (rssi < -86)
							rssi -= 1;
						if (rssi < -100)
							rssi -= 1;
						if (rssi < -103)
							rssi -= 1;
						if (rssi < -104)
							rssi -= 1;
						if (rssi < -106)
							rssi -= 1;
					}
				} else {
					if (rssi <= -6 && rssi > -39)
						rssi -= 1;
					else if (rssi <= -69) {
						rssi -= 1;
						if (rssi <= -92)
							rssi -= 1;
						if (rssi <= -99)
							rssi -= 1;
						if (rssi <= -100)
							rssi -= 1;
						if (rssi <= -102)
							rssi -= 1;
						if (rssi <= -104)
							rssi -= 1;
					}
				}
			}
			if (count > 0 && len < output_len)
				len += scnprintf(output + len, output_len - len, ",");
			if (len < output_len)
				len += scnprintf(output + len, output_len - len,
						  "%pM,%d,%d", cur->macaddr, rssi,
						  moving_average_compute(cur->snr));
			count++;
			if (count == number)
				break;
		}
		i++;
	}

	if (count > 0 && len < output_len)
		len += scnprintf(output + len, output_len - len, "\n");

	spin_unlock(&state_lock);
	return 0;
}
EXPORT_SYMBOL_IF_WLAN_EXT(nrc_stats_report);

int nrc_stats_report_count(void)
{
	struct stats_sta *cur, *next;
	int i = 0;

	spin_lock(&state_lock);
	list_for_each_entry_safe(cur, next, &state_head, list)
	{
		i++;
	}
	spin_unlock(&state_lock);
	return i;
}
EXPORT_SYMBOL_IF_WLAN_EXT(nrc_stats_report_count);

int nrc_stats_channel_noise_update(uint32_t freq, int8_t noise)
{
	struct ieee80211_channel *chan;
	int i;

	for (i = 0; i < state_channel_num; i++) {
		if (channel_noise_info[i].chan->center_freq == freq) {
			channel_noise_info[i].noise = noise;
			return 0;
		}
	}
	if (state_channel_num >= MAX_CHANNEL_NUM)
		return -1;

	chan = kmalloc(sizeof(*chan), GFP_KERNEL);
	if (!chan)
		return -1;
	memset(chan, 0, sizeof(*chan));

	channel_noise_info[state_channel_num].noise = noise;
	channel_noise_info[state_channel_num].chan = chan;
	channel_noise_info[state_channel_num].chan->center_freq = freq;
	state_channel_num++;

	DBG_STATS("[add channel noise] freq : %d, noise : %d, chan_num : %d",
		freq, noise, state_channel_num);

	return 0;
}

int nrc_stats_channel_noise_reset(void)
{
	int i;

	for (i = 0; i < state_channel_num; i++) {
		DBG_STATS("[remove channel noise] freq : %d",
			channel_noise_info[i].chan->center_freq);
		channel_noise_info[i].noise = 0;
		kfree(channel_noise_info[i].chan);
	}
	state_channel_num = 0;

	return 0;
}

struct stats_channel_noise *nrc_stats_channel_noise_report(int report_num,
							   uint32_t freq)
{
	if (freq == 0) {
		if (report_num >= state_channel_num)
			return NULL;
		else
			return &channel_noise_info[report_num];
	} else {
		int i;
		for (i = 0; i < state_channel_num; i++) {
			if (channel_noise_info[i].chan->center_freq == freq)
				return &channel_noise_info[i];
		}
	}

	return NULL;
}
