/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */
#ifndef _NRC_STATS_H_
#define _NRC_STATS_H_

#include <linux/seq_file.h>

#include "nrc-radiotap.h"

#define MAX_SHOWN_RSSI		(-10)

#define MAX_CHANNEL_NUM		40
#define TIMEOUT_CHANNEL_NOISE	60	//second

struct stats_sta {
	uint8_t macaddr[6];
	struct moving_average *snr;
	struct moving_average *rssi;

	/* Modulation of the last frame we received from this station, straight
	 * off the S1G SIG the firmware prepends. mac80211 has nowhere to get
	 * this - the driver completes transmits without filling status.rates[]
	 * and these kernels have no S1G rate-info flags - so it is kept here
	 * and read back through the sta_rate debugfs file.
	 * mcs is 0xff until a frame has been seen.
	 */
	uint8_t mcs;
	uint8_t bw;

	struct list_head list;
};

struct stats_channel_noise {
	int8_t noise;
	struct ieee80211_channel *chan;
};

int nrc_stats_fetch_tx_stats(void);
void nrc_stats_refresh_tx_stats(void);
void nrc_stats_refresh_tx_stats_enable(bool on);
uint32_t nrc_stats_calc_metric(void);
//uint32_t nrc_stats_calc_metric(int rssi);
uint32_t nrc_stats_metric(uint8_t *macaddr);
int nrc_stats_set_mesh_rssi_threshold(int rssi);
int nrc_stats_get_mesh_rssi_threshold(void);

int nrc_stats_init(void);
void nrc_stats_deinit(void);
/* @mcs is 0xff when the caller could not read one; the entry keeps its
 * previous value in that case.
 */
int nrc_stats_update(uint8_t *macaddr, int8_t snr, int8_t rssi,
		     uint8_t mcs, uint8_t bw);
int nrc_stats_rate_dump(struct seq_file *m);
int nrc_stats_add(uint8_t *macaddr, int count);
int nrc_stats_del(uint8_t *macaddr);
int nrc_stats_report(struct nrc *nw, char *output, size_t output_len,
		     int index, int number);
int nrc_stats_report_count(void);

int nrc_stats_channel_noise_update(uint32_t freq, int8_t noise);
int nrc_stats_channel_noise_reset(void);
struct stats_channel_noise *nrc_stats_channel_noise_report(int report_num, uint32_t freq);
#endif
