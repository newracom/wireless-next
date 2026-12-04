/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC Radiotap Header Definitions
 *
 * This header defines radiotap structures used for monitor mode
 * and packet capture functionality.
 */

#ifndef _NRC_RADIOTAP_H_
#define _NRC_RADIOTAP_H_

#include <linux/types.h>
#include <net/ieee80211_radiotap.h>

/**
 * struct nrc_radiotap_hdr - Standard radiotap header for S1G frames
 * @hdr: radiotap header
 * @rt_tsft: TSF timer (IEEE80211_RADIOTAP_TSFT)
 * @rt_flags: frame flags (IEEE80211_RADIOTAP_FLAGS)
 * @rt_pad: alignment pad for the channel field
 * @rt_ch_frequency: channel frequency in MHz (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_ch_flags: channel flags (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_pad2: alignment pad for the S1G TLV
 * @rt_tlv_type: TLV type (IEEE80211_RADIOTAP_TLV)
 * @rt_tlv_length: TLV length
 * @rt_s1g_known: S1G TLV: known fields
 * @rt_s1g_data1: S1G TLV: data 1
 * @rt_s1g_data2: S1G TLV: data 2
 */
struct nrc_radiotap_hdr {
	struct ieee80211_radiotap_header hdr;
	uint64_t rt_tsft;		/* IEEE80211_RADIOTAP_TSFT */
	uint8_t rt_flags;		/* IEEE80211_RADIOTAP_FLAGS */
	uint8_t rt_pad;			/* pad for IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_frequency;	/* IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_flags;
	uint16_t rt_pad2;		/* pad for IEEE80211_RADIOTAP_TLV:S1G */
	uint16_t rt_tlv_type;		/* IEEE80211_RADIOTAP_TLV */
	uint16_t rt_tlv_length;
	uint16_t rt_s1g_known;
	uint16_t rt_s1g_data1;
	uint16_t rt_s1g_data2;
} __packed;

/**
 * struct nrc_radiotap_hdr_agg - Radiotap header for aggregated frames
 * @hdr: radiotap header
 * @rt_tsft: TSF timer (IEEE80211_RADIOTAP_TSFT)
 * @rt_flags: frame flags (IEEE80211_RADIOTAP_FLAGS)
 * @rt_pad: alignment pad for the channel field
 * @rt_ch_frequency: channel frequency in MHz (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_ch_flags: channel flags (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_pad2: alignment pad for the A-MPDU status field
 * @rt_ampdu_ref: A-MPDU reference number (IEEE80211_RADIOTAP_AMPDU_STATUS)
 * @rt_ampdu_flags: A-MPDU flags
 * @rt_ampdu_crc: A-MPDU delimiter CRC
 * @rt_ampdu_reserved: reserved
 * @rt_tlv_type: TLV type (IEEE80211_RADIOTAP_TLV)
 * @rt_tlv_length: TLV length
 * @rt_s1g_known: S1G TLV: known fields
 * @rt_s1g_data1: S1G TLV: data 1
 * @rt_s1g_data2: S1G TLV: data 2
 */
struct nrc_radiotap_hdr_agg {
	struct ieee80211_radiotap_header hdr;
	uint64_t rt_tsft;		/* IEEE80211_RADIOTAP_TSFT */
	uint8_t rt_flags;		/* IEEE80211_RADIOTAP_FLAGS */
	uint8_t rt_pad;			/* pad for IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_frequency;	/* IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_flags;
	uint16_t rt_pad2;		/* pad for IEEE80211_RADIOTAP_AMPDU_STATUS */
	uint32_t rt_ampdu_ref;		/* IEEE80211_RADIOTAP_AMPDU_STATUS */
	uint16_t rt_ampdu_flags;
	uint8_t rt_ampdu_crc;
	uint8_t rt_ampdu_reserved;
	uint16_t rt_tlv_type;		/* IEEE80211_RADIOTAP_TLV */
	uint16_t rt_tlv_length;
	uint16_t rt_s1g_known;
	uint16_t rt_s1g_data1;
	uint16_t rt_s1g_data2;
} __packed;

/**
 * struct nrc_radiotap_hdr_ndp - Radiotap header for NDP frames
 * @hdr: radiotap header
 * @rt_tsft: TSF timer (IEEE80211_RADIOTAP_TSFT)
 * @rt_flags: frame flags (IEEE80211_RADIOTAP_FLAGS)
 * @rt_pad: alignment pad for the channel field
 * @rt_ch_frequency: channel frequency in MHz (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_ch_flags: channel flags (IEEE80211_RADIOTAP_CHANNEL)
 * @rt_rssi: signal in dBm (IEEE80211_RADIOTAP_DBM_ANTSIGNAL)
 * @rt_zero_length_psdu: 0-length PSDU type (IEEE80211_RADIOTAP_0_LENGTH_PSDU)
 */
struct nrc_radiotap_hdr_ndp {
	struct ieee80211_radiotap_header hdr;
	uint64_t rt_tsft;		/* IEEE80211_RADIOTAP_TSFT */
	uint8_t rt_flags;		/* IEEE80211_RADIOTAP_FLAGS */
	uint8_t rt_pad;			/* pad for IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_frequency;	/* IEEE80211_RADIOTAP_CHANNEL */
	uint16_t rt_ch_flags;
	uint8_t rt_rssi;		/* IEEE80211_RADIOTAP_DBM_ANTSIGNAL */
	uint8_t rt_zero_length_psdu;	/* IEEE80211_RADIOTAP_0_LENGTH_PSDU */
} __packed;

/**
 * struct nrc_local_radiotap_hdr - Local radiotap header for TX injection
 * @hdr: radiotap header
 * @rt_tsft: TSF timer
 * @rt_flags: frame flags
 * @rt_rate: TX rate
 * @rt_channel: channel frequency
 * @rt_chbitmask: channel flags
 */
struct nrc_local_radiotap_hdr {
	struct ieee80211_radiotap_header hdr;
	__le64 rt_tsft;
	u8 rt_flags;
	u8 rt_rate;
	__le16 rt_channel;
	__le16 rt_chbitmask;
} __packed;

/**
 * struct nrc_tx_stats - TX statistics structure
 * @mcs: MCS index
 * @bw: bandwidth
 * @gi: guard interval
 */
struct nrc_tx_stats {
	uint32_t mcs;
	uint32_t bw;
	uint32_t gi;
};

#endif /* _NRC_RADIOTAP_H_ */
