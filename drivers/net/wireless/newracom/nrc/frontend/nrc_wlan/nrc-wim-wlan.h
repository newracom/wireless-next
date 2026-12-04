/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * WLAN-specific WIM (Wireless Interface Message) Functions
 *
 * This file contains WLAN-specific WIM command builders and handlers.
 * These functions use the core WIM infrastructure (nrc_wim_alloc_skb,
 * nrc_wim_skb_add_tlv, nrc_wim_send/_send_sync) to construct and send
 * WLAN-specific commands to firmware.
 */

#ifndef _NRC_WIM_WLAN_H_
#define _NRC_WIM_WLAN_H_

#include <linux/types.h>
#include <net/mac80211.h>

/* Forward declarations */
struct nrc_hif_device;
struct ieee80211_vif;
struct ieee80211_sta;
struct ieee80211_key_conf;
struct cfg80211_scan_request;
struct ieee80211_scan_ies;
struct cfg80211_sched_scan_request;

/* WIM AMPDU action enum - matches firmware definition */
enum WIM_AMPDU_ACTION;

/*
 * Station management
 */
int nrc_wim_wlan_change_sta(struct ieee80211_vif *vif, struct ieee80211_sta *sta,
			    u8 cmd, bool sleep, gfp_t gfp);

int nrc_wim_wlan_set_sta_type(struct ieee80211_vif *vif);
int nrc_wim_wlan_set_sta_txpwr(struct ieee80211_vif *vif,
				struct ieee80211_sta *sta, u8 txpwr);
int nrc_wim_wlan_unset_sta_type(struct ieee80211_vif *vif);

/*
 * MAC address management
 */
int nrc_wim_wlan_set_mac_addr(struct ieee80211_vif *vif);
int nrc_wim_wlan_set_p2p_addr(struct ieee80211_vif *vif);

/*
 * Scan operations
 */
int nrc_wim_wlan_hw_scan(struct ieee80211_vif *vif,
			 struct cfg80211_scan_request *req,
			 struct ieee80211_scan_ies *ies);

int nrc_wim_wlan_sched_scan_start(struct ieee80211_vif *vif,
				  struct cfg80211_sched_scan_request *req,
				  struct ieee80211_scan_ies *ies);

int nrc_wim_wlan_sched_scan_stop(struct ieee80211_vif *vif);

/*
 * Key management
 */
enum wim_cipher_type nrc_wim_wlan_to_wim_cipher_type(u32 cipher);

bool nrc_wim_wlan_key_host_pn(struct ieee80211_vif *vif,
			      struct ieee80211_key_conf *key);

int nrc_wim_wlan_install_key(enum set_key_cmd cmd, struct ieee80211_vif *vif,
			     struct ieee80211_sta *sta,
			     struct ieee80211_key_conf *key);

/*
 * AMPDU operations
 */
int nrc_wim_wlan_ampdu_action(struct ieee80211_vif *vif,
			      enum WIM_AMPDU_ACTION action,
			      struct ieee80211_sta *sta, u16 tid);

/*
 * TSF operations
 */
int nrc_wim_wlan_get_tsf(struct ieee80211_vif *vif, u64 *tsf);

/*
 * Read one value (TLV @type) from the FW
 */
int nrc_wim_wlan_get(struct nrc_hif_device *hdev, struct ieee80211_vif *vif,
		     u16 type, void *arg, u16 arg_len, void *val, u16 len,
		     int timeout);

/* FW response TLVs this module rejected (debugfs rx_drops).
 * Module-global: counts across all devices and persists until module unload. */
extern atomic_t nrc_wlan_wim_tlv_drop;

#endif /* _NRC_WIM_WLAN_H_ */
