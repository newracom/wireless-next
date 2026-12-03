/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC Core Definitions - Main driver structures and types
 */

#ifndef _NRC_H_
#define _NRC_H_

#include "nrc-build-config.h"
#include <linux/etherdevice.h>
#include <linux/rtnetlink.h>
#include <linux/firmware.h>
#include <linux/sched.h>
#include <linux/interrupt.h>
#include <linux/circ_buf.h>
#include <linux/completion.h>
#include <net/cfg80211.h>
#include <net/mac80211.h>
#include <net/ieee80211_radiotap.h>
#include "nrc-twt.h"
#include "nrc-wim-types.h"
#include "nrc-ps-common.h"
#include "nrc-params.h"
#include "nrc-hif-defs.h"

/* Forward declarations for TWT structures */
struct nrc_twt_sched;

#define NRC_DRIVER_NAME "nrc80211"
#define DEFAULT_INTERFACE_NAME "nrc"

struct nrc_hif_device;

enum NRC_SCAN_MODE {
	NRC_SCAN_MODE_IDLE = 0,
	NRC_SCAN_MODE_ACTIVE_SCANNING,
	NRC_SCAN_MODE_PASSIVE_SCANNING,
	NRC_SCAN_MODE_SCHED_SCANNING,
	NRC_SCAN_MODE_ABORTING,
	NRC_SCAN_MODE_MAX,
};

enum ieee80211_tx_ba_state {
	IEEE80211_BA_NONE,
	IEEE80211_BA_REQUEST,
	IEEE80211_BA_ACCEPT,
	IEEE80211_BA_REJECT,
	IEEE80211_BA_CLOSE,
	IEEE80211_BA_DISABLE,
	IEEE80211_BA_BACKOFF,
};

enum NRC_AMPDU_MODE {
	NRC_AMPDU_DISABLE, //AMPDU disabled
	NRC_AMPDU_MANUAL, //AMPDU enabled (manual)
	NRC_AMPDU_AUTO, //AMPDU enabled (auto)
};

struct fwinfo_t {
	enum NRC_FW_STATE state; /* HW state from EIRQ_STATUS */
	uint32_t ready;
	uint32_t version;
	uint16_t chip_rev_num;
	uint32_t tx_head_size;
	uint32_t rx_head_size;
	uint32_t payload_align;
	uint32_t buffer_size;
	uint16_t hw_version;
};

struct vif_capabilities {
	uint64_t cap_mask;
};

struct nrc_capabilities {
	uint64_t cap_mask;
	uint32_t bss_max_idle;
	uint8_t max_vif;
	struct vif_capabilities vif_caps[NR_NRC_VIF];
};

#define BSS_MAX_ILDE_DEAUTH_LIMIT_COUNT \
	3 /* Keep Alive Timeout Limit Count on AP */
#define S1G_UNSCALED_INTERVAL_MAX (0x3fff)
struct nrc_max_idle {
	bool enable;
	u16 period;
	u8 options;
	u16 timeout_cnt;

	unsigned long idle_period; /*AP : SEC, STA : jiffies) */
	unsigned long sta_idle_timer;
};

/* Private txq driver data structure */
struct nrc_txq {
	u16 hw_queue; /* 0: AC_BK, 1: AC_BE, 2: AC_VI, 3: AC_VO */
	struct list_head list;
	unsigned long nr_fw_queueud;
	unsigned long nr_push_allowed;
	struct ieee80211_vif vif;
	struct ieee80211_sta *sta;
};

struct wim_response {
	struct mutex waiter; /* one request of this cmd from send to response */
	spinlock_t lock; /* protects work, skb and waiting */
	struct completion work;
	struct sk_buff *skb;
	bool waiting; /* a request waits for the response of this cmd */
};

struct nrc {
	struct device *dev;
	struct nrc_hif_device *hdev;

	struct ieee80211_hw *hw;
	struct ieee80211_vif *vif[NR_NRC_VIF];
	int nr_active_vif;
	bool enable_vif[NR_NRC_VIF];
	spinlock_t vif_lock;
	bool promisc;
	struct ieee80211_supported_band bands[NUM_NL80211_BANDS];

	u64 tsf_offset;
	u32 sleep_ms;
	struct nrc_txq ntxq[NRC_QUEUE_MAX];

	struct mutex state_mtx;
	atomic_t scan_mode; /* NRC_SCAN_MODE values (atomic) */
	struct delayed_work check_start;
	struct tasklet_struct tx_tasklet;
	struct delayed_work idle_work;
	struct delayed_work beacon_loss_work;
	/* a station's channel switch in progress per vif (debugfs sta_csa) */
	struct nrc_sta_csa {
		bool active;
		u32 freq;
		u8 count;
		u16 beacon_int;
		unsigned long at;
		unsigned long done_at;	/* finished by the driver */
	} sta_csa[NR_NRC_VIF];
	int sta_csa_index;
	struct delayed_work sta_csa_work;

	/* AP, mesh: target TSF kept across a target restart, per vif index (nrc_ap_tsf_*) */
	struct {
		u64 tsf;	/* target TSF read at host_us */
		u64 host_us;	/* boottime just before that read, 0: none yet */
		bool restore;	/* give it back with the next beacon enable */
	} ap_tsf[NR_NRC_VIF];
	struct delayed_work ap_tsf_work;

	/**
	 * This CC should be followed "ISO 3166-1 alpha-2" code.
	 */
	char alpha2[2];
	bool reg_locked;	/* hint taken or STA linked */

	/* Per-radio channel state (single radio — same for all VIFs) */
	u8 frame_seqno;
	u8 band;
	u16 center_freq;

	bool invoke_beacon_loss;
	struct timer_list dynamic_ps_timer;
	struct work_struct dynamic_ps_work;
	/*
	 * ps_busy_delay_ms - temporary PS sleep entry delay (ms)
	 *
	 * Set by operations that need the device to stay awake for a short
	 * period even after the normal dynamic-PS timeout expires (e.g. BA
	 * session setup, netlink commands, TX bursts).  When non-zero the
	 * dynamic-PS work handler re-arms the timer once and then clears it,
	 * effectively deferring sleep entry by this amount.
	 *
	 * This is NOT the base dynamic-PS timeout (hw->conf.dynamic_ps_timeout
	 * / hdev->ps.timeout).  It is a one-shot busy-guard overlay.
	 *
	 * Written from nrc_ps_dyn_start() (any context) and the dynamic_ps_work
	 * handler (process context) — use atomic_t to avoid data races.
	 */
	atomic_t ps_busy_delay_ms;

	/* sync power management operation between
	 * mac80211 config and host interface
	 * Note: hif_*_stopped completions removed as unused */
	uint32_t vendor_arg;

	bool amsdu_supported;
	bool block_frame;
	bool ampdu_reject;
	bool ampdu_started;
	bool idle_state;

	/* tx */
	spinlock_t txq_lock;
	struct list_head txq;

	/* p2p remain on channel */
	struct delayed_work roc_finish;

	/* beacon interval (AP) */
	u16 beacon_int;

	/* STA: beacon intervals without a beacon before a beacon loss */
	u32 beacon_loss_count;

	/*
	 * Guards every vif's vendor_skb and the vendor command backup lists.
	 * Taken after the wiphy lock and state_mtx, never before them.
	 */
	struct mutex vendor_ie_mtx;

	/* WLAN module stopping state - prevents RX processing during unregister */
	atomic_t hw_unregistering;

	/* RX gate: open between mac80211 .start and .stop (nrc_mac_rx_deliver) */
	spinlock_t rx_gate_lock;
	bool rx_gate_open;

	/* set frag threshold by mac80211 */
	s32 frag_threshold;

	bool twt_requester;
	bool twt_responder;

	struct nrc_twt_sched *twt_sched;
	u64 twt_sched_interval;

	/* Module parameters structure (shared pointer) */
	struct nrc_params *params;

	/* Debug structure (shared pointer) */
	struct nrc_debug *debug;
	struct dentry *debugfs;
	/* Inputs the WLAN frontend dropped or rejected (debugfs rx_drops) */
	struct {
		atomic_t rx_short;	/* 802.11 frame too short */
		atomic_t twt_ie_short;	/* TWT element too short */
		atomic_t rx_handler;	/* frame an RX handler refused */
	} drops;
};

/* Vendor specific elements for one vif, one buffer per frame type */
struct nrc_vendor_skbs {
	struct sk_buff *beacon;
	struct sk_buff *probe_req;
	struct sk_buff *probe_rsp;
	struct sk_buff *assoc_req;
};

/* vif driver data structure */
struct nrc_vif {
	struct nrc *nw;
	int index;
	struct net_device *dev;

	/* power save */
	bool ps_polling;

	/* MLME */
	spinlock_t preassoc_sta_lock;
	struct list_head preassoc_sta_list;

	/* inactivity: BSS max idle timer, owned by nrc-pm.c */
	u32 max_idle_period;
	struct timer_list max_idle_timer;
	bool max_idle_ready;	/* initialized (once per vif) */
	bool max_idle_active;	/* the callback may re-arm it */

	/*
	 * Vendor specific elements, owned by nrc-mac80211.c. Kept per vif:
	 * vendor commands arrive on a netdev and the firmware stores them
	 * per vif. A HW restart re-adds the vif and keeps them.
	 */
	struct nrc_vendor_skbs vendor_skb;
	/* removes the wowlan pattern element (AP) */
	struct delayed_work rm_vendor_ie_wowlan_pattern;
	/* removes the remote command element after its countdown (AP) */
	struct delayed_work remotecmd_work;
	bool vendor_ready;	/* works initialized (once per vif) */

	/* CQM offload (per-VIF for multi-STA support) */
	struct timer_list bcn_mon_timer;
	unsigned long beacon_timeout;
	bool is_bcn_timeout;

	/* Association state (per-VIF for multi-STA support) */
	bool associated;
	u16 aid;
	u32 cipher_pairwise;

	/* true once a WIM_CMD_SET channel TLV has been sent to FW for this VIF */
	bool fw_channel_set;

#if IS_ENABLED(CONFIG_NRC7394_IW_TXPOWER)
	u32 txpwr_sent;	/* last iw txpower sent to FW */
#endif

	/* P2p client NoA */
	struct ieee80211_noa_data noa;
};

#define to_ieee80211_vif(v) \
	container_of((void *)v, struct ieee80211_vif, drv_priv)

#define to_i_vif(v) ((struct nrc_vif *)(v)->drv_priv)

static inline int hw_vifindex(struct ieee80211_vif *vif)
{
	struct nrc_vif *i_vif;

	if (vif == NULL)
		return 0;

	i_vif = to_i_vif(vif);
	return i_vif->index;
}

/**
 * nrc_has_associated_sta_vif - check if any STA VIF is currently associated
 * @nw: driver state
 *
 * Return: true if at least one STA-type VIF has completed association.
 */
static inline bool nrc_has_associated_sta_vif(struct nrc *nw)
{
	int i;

	for (i = 0; i < NR_NRC_VIF; i++) {
		if (nw->vif[i] && nw->vif[i]->type == NL80211_IFTYPE_STATION &&
		    to_i_vif(nw->vif[i])->associated)
			return true;
	}
	return false;
}

struct tx_ba_session {
	struct nrc_sta *sta;
	u16 tid;
	enum ieee80211_tx_ba_state state;
	uint32_t ba_req_last_jiffies;
	unsigned long addba_jiffies;	/* TX_START: the ADDBA request goes out */
	unsigned long retry_jiffies;	/* IEEE80211_BA_BACKOFF: ask again from then on */
	u8 fails;			/* ADDBA requests in a row that failed */
	struct work_struct ba_session_work;
};

struct rx_ba_session {
	bool started;
	u16 sn;
	u16 buf_size;
};

/* sta driver data structure */
struct nrc_sta {
	struct nrc *nw;
	struct ieee80211_vif *vif;
	/*struct ieee80211_sta *sta;*/

	enum ieee80211_sta_state state;
	struct list_head list;

	/* keys: published by set_key after the FW install succeeds, read by RX
	 * (and the deauth helper) under RCU */
	struct ieee80211_key_conf __rcu *ptk;
	struct ieee80211_key_conf __rcu *gtk;

	/* period */
	uint16_t listen_interval;
	struct nrc_max_idle max_idle;

	/* Block Ack Session per TID */
	struct tx_ba_session tx_ba_session[NRC_MAX_TID];
	struct rx_ba_session rx_ba_session[NRC_MAX_TID];

	/* TWT */
	struct nrc_twt twt;
};

#define to_ieee80211_sta(s) \
	container_of((void *)s, struct ieee80211_sta, drv_priv)

#define to_i_sta(s) ((struct nrc_sta *)(s)->drv_priv)

#endif
