// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * Power management features
 */
/* Linux kernel headers */
#include <linux/debugfs.h>
#include <linux/etherdevice.h>
#include <linux/ieee80211.h>
#include <linux/if_arp.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/rtnetlink.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

/* Linux networking headers */
#include <net/dst.h>
#include <net/genetlink.h>
#include <net/ieee80211_radiotap.h>
#include <net/mac80211.h>
#include <net/xfrm.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers */
#include "nrc-mac80211.h"
#include "nrc-pm.h"

/**
 * DOC: STA powersaving
 */

#define BSS_MAX_IDLE_TIMER_PERIOD_MS 1000

/*
 * Stations disconnected within a single max-idle timer tick.
 *
 * The deauth path allocates an skb and walks the whole TX stack, so it must not
 * run with preassoc_sta_lock held. Expired stations are therefore collected
 * under the lock and disconnected after it is released; stations beyond this
 * batch keep their expiry pending and are retried on the next tick.
 */
#define BSS_MAX_IDLE_DEAUTH_BATCH 8

int nrc_tx_h_sta_pm(struct nrc_trx_data *tx)
{
	struct ieee80211_hw *hw = tx->nw->hw;
	struct sk_buff *skb = tx->skb;
	struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);
	struct ieee80211_hdr *mh = (void *)skb->data;
	__le16 fc = mh->frame_control;

	if (!ieee80211_hw_check(hw, SUPPORTS_PS) ||
	    !(hw->conf.flags & IEEE80211_CONF_PS) ||
	    hw->conf.dynamic_ps_timeout > 0)
		return 0;

	if (tx->vif->type != NL80211_IFTYPE_STATION)
		return 0;

	/*
	 * mac80211 does not set PM field for normal data frames, so we
	 * need to update that based on the current PS mode.
	 */
	if (!(txi->flags & IEEE80211_TX_CTL_NO_ACK) && ieee80211_is_data(fc) &&
	    !ieee80211_has_pm(fc)) {
		mh->frame_control |= cpu_to_le16(IEEE80211_FCTL_PM);
		fc = mh->frame_control;
	}

	if (ieee80211_is_pspoll(fc)) {
		struct nrc_vif *i_vif = to_i_vif(tx->vif);

		i_vif->ps_polling = true;
	}

	return 0;
}

static void nrc_mac_rx_fictitious_ps_poll_response(struct ieee80211_vif *vif)
{
	struct nrc_vif *nvif = (struct nrc_vif *)vif->drv_priv;
	struct nrc *nw = nvif->nw;
	struct sk_buff *skb;
	struct ieee80211_hdr_3addr *nullfunc;
	struct ieee80211_rx_status *status;

#if KERNEL_VERSION(6, 1, 0) <= LINUX_VERSION_CODE
	skb = ieee80211_nullfunc_get(nw->hw, vif, vif->bss_conf.link_id, false);
#else
	skb = ieee80211_nullfunc_get(nw->hw, vif, false);
#endif
	if (!skb)
		return;

	nullfunc = (struct ieee80211_hdr_3addr *)skb->data;
	nullfunc->frame_control =
		cpu_to_le16(IEEE80211_FTYPE_DATA | IEEE80211_STYPE_NULLFUNC |
			    IEEE80211_FCTL_FROMDS);

	/* RA: vif->addr,TA = SA: vif->bss_conf->bssid */
	ether_addr_copy(nullfunc->addr1, vif->addr);
	ether_addr_copy(nullfunc->addr2, vif->bss_conf.bssid);
	ether_addr_copy(nullfunc->addr3, vif->bss_conf.bssid);

	status = IEEE80211_SKB_RXCB(skb);
	memset(status, 0, sizeof(*status));
	status->freq = nw->center_freq;
	status->band = nw->band;
	status->rate_idx = 0;

	/* Track FRAME SKB allocation (RX path) - manually added as nullfunc_get is kernel function */
	NRC_SKB_TRACK_ALLOC(nw->hdev, skb, HIF_TYPE_FRAME, true, false);

	nrc_mac_rx_deliver(nw, skb);

	/* Track FRAME SKB free (RX path - passed to kernel) */
	NRC_SKB_TRACK_FREE(nw->hdev, NULL, HIF_TYPE_FRAME, true, true);
}

/**
 * nrc_rx_h_fixup_ps_poll_sp() - fix up the incomplete PS-Poll SP
 * @rx: received frame and its context
 *
 * Once a non-AP STA does not receive a buffered frame in response
 * to the PS-Poll it sent, the mac80211 does not send further PS-Poll
 * even if TIM in the subsequent beacons includes the AID for this STA,
 * until it receives a unicast frame destined to it.
 *
 * Our workaround is to pretend as if we had received a Null frame from
 * the AP, when we receive another beacon from the AP (whether or not
 * TIM includes the STA).
 *
 * Return: 0 (the frame always continues).
 */
int nrc_rx_h_fixup_ps_poll_sp(struct nrc_trx_data *rx)
{
	struct ieee80211_hw *hw = rx->nw->hw;
	struct nrc_vif *i_vif = to_i_vif(rx->vif);
	struct ieee80211_hdr *mh = (void *)rx->skb->data;
	__le16 fc = mh->frame_control;
	u8 *sa;

	if (!(hw->conf.flags & IEEE80211_CONF_PS) ||
	    hw->conf.dynamic_ps_timeout > 0)
		return 0;

	/*
	 * I am only interested if @rx->vif is of STATION type, and
	 * it is in PS-Poll service period
	 */
	if (rx->vif->type != NL80211_IFTYPE_STATION || !i_vif->ps_polling)
		return 0;

	/* A frame that ends before its source address has nothing to match */
	sa = ieee80211_get_SA(mh);
	if (sa + ETH_ALEN > rx->skb->data + rx->skb->len)
		return 0;

	/* This frame is not coming from the serving AP */
	if (!ether_addr_equal(sa, rx->vif->bss_conf.bssid))
		return 0;

	if (ieee80211_is_beacon(fc)) {
		i_vif->ps_polling = false;
		nrc_mac_rx_fictitious_ps_poll_response(rx->vif);
	} else if (ieee80211_is_data(fc))
		i_vif->ps_polling = false;

	return 0;
}

/**
 * DOC: 802.11v
 *
 */

static u8 *find_bss_max_idle_ie(struct sk_buff *skb)
{
	struct ieee80211_mgmt *mgmt = (void *)skb->data;
	__le16 fc = mgmt->frame_control;
	u8 *start, *end, *pos;

	if (ieee80211_is_assoc_req(fc))
		start = (u8 *)mgmt->u.assoc_req.variable;
	else if (ieee80211_is_reassoc_req(fc))
		start = (u8 *)mgmt->u.reassoc_req.variable;
	else if (ieee80211_is_assoc_resp(fc) || ieee80211_is_reassoc_resp(fc))
		start = (u8 *)mgmt->u.assoc_resp.variable;
	else
		return NULL;

	end = skb->data + skb->len;

	/* A frame shorter than its fixed fields has no elements to search */
	if (end <= start)
		return NULL;

	pos = (u8 *)cfg80211_find_ie(WLAN_EID_BSS_MAX_IDLE_PERIOD, start,
				     end - start);
	if (!pos || pos[1] != 3)
		return NULL;

	return pos + 2;
}

static int nrc_disconnect_sta(struct ieee80211_vif *vif,
			      struct ieee80211_sta *sta)
{
	struct nrc_sta *i_sta = to_i_sta(sta);
	struct ieee80211_hw *hw = i_sta->nw->hw;
	struct sk_buff *skb;
	struct ieee80211_tx_info *txi;
	struct ieee80211_tx_control control = {
		.sta = sta,
	};

	/* Send a deauth to @sta */
	rcu_read_lock();
	skb = nrc_deauth_get(hw, sta->addr, vif->addr, vif->addr,
			     WLAN_REASON_DISASSOC_DUE_TO_INACTIVITY, sta,
			     true);
	if (!skb)
		goto unlock_deauth;

	skb_set_queue_mapping(skb, IEEE80211_AC_VO);

	txi = IEEE80211_SKB_CB(skb);
	txi->control.vif = vif;

	nrc_mac_tx_process(hw, &control, skb, false);

unlock_deauth:
	rcu_read_unlock();
	/* Pretend to receive a deauth from @sta */
	skb = nrc_deauth_get(hw, vif->addr, sta->addr, vif->addr,
			     WLAN_REASON_DEAUTH_LEAVING, sta, false);
	if (!skb)
		return -1;

	nrc_mac_rx_deliver(hw->priv, skb);
	/* Track FRAME SKB free (RX path - passed to kernel) */
	NRC_SKB_TRACK_FREE(i_sta->nw->hdev, NULL, HIF_TYPE_FRAME, true, true);

	return 0;
}

/* AP tick: age the associated STAs and disconnect idle ones. */
static unsigned long ap_max_idle_age(struct nrc_vif *i_vif)
{
	struct nrc_sta *i_sta = NULL, *tmp = NULL;
	unsigned long flags;
	u8 deauth_addr[BSS_MAX_IDLE_DEAUTH_BATCH][ETH_ALEN];
	int n_deauth = 0, deferred = 0, i;

	spin_lock_irqsave(&i_vif->preassoc_sta_lock, flags);
	list_for_each_entry_safe(i_sta, tmp, &i_vif->preassoc_sta_list, list)
	{
		struct ieee80211_sta *sta;

		if (!i_sta->max_idle.sta_idle_timer)
			continue;
		if (--i_sta->max_idle.sta_idle_timer != 0)
			continue;

		sta = to_ieee80211_sta(i_sta);

		/* TO DO - BSS_MAX_ILDE_DEAUTH_LIMIT_COUNT -> 0 */
		if (++i_sta->max_idle.timeout_cnt <
		    BSS_MAX_ILDE_DEAUTH_LIMIT_COUNT) {
			/* Re-arm the timer
				: apply backoff for avoiding frequent deauth */
			i_sta->max_idle.sta_idle_timer =
				i_sta->max_idle.idle_period;
			DBG_MAC("[AP] keep-alive timeout: cnt=%d limit=%d rearm=%lu sta=%pM",
				i_sta->max_idle.timeout_cnt,
				BSS_MAX_ILDE_DEAUTH_LIMIT_COUNT,
				i_sta->max_idle.sta_idle_timer, sta->addr);
			continue;
		}

		/*
		 * Inactivity (BSS MAX IDLE) timeout => disconnect the station.
		 * Only record the address here: the deauth path must run with
		 * the lock released. Keep the expiry pending when the batch is
		 * full so the station is retried on the next tick instead of
		 * being silently skipped.
		 */
		if (n_deauth == ARRAY_SIZE(deauth_addr)) {
			i_sta->max_idle.sta_idle_timer =
				i_sta->max_idle.idle_period;
			i_sta->max_idle.timeout_cnt--;
			deferred++;
			continue;
		}

		i_sta->max_idle.timeout_cnt = 0;
		ether_addr_copy(deauth_addr[n_deauth++], sta->addr);
	}
	spin_unlock_irqrestore(&i_vif->preassoc_sta_lock, flags);

	if (deferred)
		DBG_MAC("[AP] keep-alive: %d disconnect(s) deferred to next tick",
			deferred);

	/*
	 * Disconnect outside the lock. The station may have been removed in the
	 * meantime, so resolve it again; the result is only valid under RCU.
	 */
	for (i = 0; i < n_deauth; i++) {
		struct ieee80211_vif *vif = to_ieee80211_vif(i_vif);
		struct ieee80211_sta *sta;

		rcu_read_lock();
		sta = nrc_find_all_sta(vif, deauth_addr[i]);
		if (sta) {
			DBG_MAC("[AP] keep-alive fail! Disconnecting inactive sta:%pM",
				sta->addr);
			nrc_disconnect_sta(vif, sta);
		}
		rcu_read_unlock();
	}

	return msecs_to_jiffies(BSS_MAX_IDLE_TIMER_PERIOD_MS);
}

#define IEEE80211_STYPE_QOS_NULL 0x00C0
struct ieee80211_hdr_3addr_qos {
	u16 frame_control;
	u16 duration_id;
	u8 addr1[ETH_ALEN];
	u8 addr2[ETH_ALEN];
	u8 addr3[ETH_ALEN];
	u16 seq_ctl;
	u16 qc;
};

/* STA tick: send a keep-alive before the AP's max idle period runs out. */
static unsigned long sta_max_idle_keep_alive(struct nrc_vif *i_vif)
{
	struct ieee80211_hw *hw = i_vif->nw->hw;
	unsigned long next;
	struct nrc_sta *i_sta = NULL, *tmp = NULL, *tmp_sta = NULL;
	unsigned long flags;
	struct ieee80211_tx_control control;
	struct ieee80211_chanctx_conf *chanctx_conf;
	struct sk_buff *skb;
	int band;
	struct ieee80211_hdr_3addr_qos *qosnullfunc;

	/*
	 * RCU read-side critical section required for accessing RCU-protected
	 * data structures in mac80211 (e.g., chanctx_conf via rcu_dereference).
	 * Timer callbacks run in softirq context without implicit RCU protection.
	 *
	 * Protects:
	 * - rcu_dereference(vif->chanctx_conf) at line 410/412
	 * - ieee80211_tx_prepare_skb() which internally uses rcu_dereference()
	 *   for key selection (net/mac80211/tx.c:592, 606)
	 */
	rcu_read_lock();

	spin_lock_irqsave(&i_vif->preassoc_sta_lock, flags);
	list_for_each_entry_safe(tmp_sta, tmp, &i_vif->preassoc_sta_list, list)
	{
		i_sta = tmp_sta;
		break;
	}
	spin_unlock_irqrestore(&i_vif->preassoc_sta_lock, flags);

	if (!i_sta) {
		DBG_MAC("Fail to sending a keep-alive. Fail to find nrc_sta");
		rcu_read_unlock();
		return 0;
	}
	control.sta = to_ieee80211_sta(i_sta);

	/* In TIM deep sleep the firmware (uCode) sends the keep-alive itself */
	if (i_sta->nw->params->power_save == NRC_PS_DEEPSLEEP_TIM &&
	    (NRC_PS_IS_SLEEPING(i_sta->nw->hdev) ||
	     NRC_PS_IS_ASLEEP(i_sta->nw->hdev))) {
		DBG_MAC("%s: skipping a keep-alive (QoS Null Frame)", __func__);
		goto skip_qos_null;
	}

	DBG_MAC("%s: sending a keep-alive (QoS Null Frame)", __func__);
	/* Send a Null frame as a keep alive frame */
#if KERNEL_VERSION(6, 1, 0) <= LINUX_VERSION_CODE
	skb = ieee80211_nullfunc_get(hw, i_sta->vif,
				     i_sta->vif->bss_conf.link_id, false);
#else
	skb = ieee80211_nullfunc_get(hw, i_sta->vif, false);
#endif
	if (!skb)
		goto done;
	skb_put(skb, 2);
	qosnullfunc = (struct ieee80211_hdr_3addr_qos *)skb->data;
	qosnullfunc->frame_control |= cpu_to_le16(IEEE80211_STYPE_QOS_NULL);
	qosnullfunc->qc = cpu_to_le16(7);
	skb_set_queue_mapping(skb, IEEE80211_AC_VO);

#ifdef NRC_USE_BSS_CHAN_CONF
	chanctx_conf = rcu_dereference(i_sta->vif->bss_conf.chanctx_conf);
#else
	chanctx_conf = rcu_dereference(i_sta->vif->chanctx_conf);
#endif /* ifdef NRC_USE_BSS_CHAN_CONF */
	if (!chanctx_conf)
		goto drop;

	band = chanctx_conf->def.chan->band;
	if (!ieee80211_tx_prepare_skb(hw, i_sta->vif, skb, band, NULL))
		goto done;

	nrc_mac_tx_process(hw, &control, skb, true);

done:
skip_qos_null:
	next = i_sta->max_idle.idle_period;	/* read while i_sta is protected */
	rcu_read_unlock();
	return next;
drop:
	dev_kfree_skb_any(skb);
	rcu_read_unlock();
	return 0;
}

/*
 * BSS max idle timer, one per vif: AP ages its STAs (ap_max_idle_age), a STA
 * sends keep-alives (sta_max_idle_keep_alive). It is initialized once when
 * the vif is added; start/stop are the only other users. The callback
 * re-arms only while max_idle_active is set, so stop cannot race with it.
 */
static void max_idle_timer_fn(struct timer_list *t)
{
	struct nrc_vif *i_vif = from_timer(i_vif, t, max_idle_timer);
	unsigned long next;

	if (to_ieee80211_vif(i_vif)->type == NL80211_IFTYPE_AP)
		next = ap_max_idle_age(i_vif);
	else
		next = sta_max_idle_keep_alive(i_vif);

	if (next && READ_ONCE(i_vif->max_idle_active))
		mod_timer(&i_vif->max_idle_timer, jiffies + next);
}

/* Called from add_interface on a cleared vif. */
void nrc_max_idle_timer_init(struct nrc_vif *i_vif)
{
	timer_setup(&i_vif->max_idle_timer, max_idle_timer_fn, 0);
	i_vif->max_idle_ready = true;
}

static void max_idle_timer_start(struct nrc_vif *i_vif, unsigned long delay)
{
	WRITE_ONCE(i_vif->max_idle_active, true);
	mod_timer(&i_vif->max_idle_timer, jiffies + delay);
}

void nrc_max_idle_ap_start(struct nrc_vif *i_vif)
{
	DBG_STATE("vif(%d) Start AP bss_max_idle timer", i_vif->index);
	max_idle_timer_start(i_vif, msecs_to_jiffies(BSS_MAX_IDLE_TIMER_PERIOD_MS));
}

/* Safe whether or not the timer was started. */
void nrc_max_idle_timer_stop(struct nrc_vif *i_vif)
{
	if (!i_vif->max_idle_ready)
		return;
	WRITE_ONCE(i_vif->max_idle_active, false);
	del_timer_sync(&i_vif->max_idle_timer);
}

/**
 * nrc_sta_h_bss_max_idle_period() - enable/disable BSS idle period
 * @hw: the hardware
 * @vif: interface of @sta
 * @sta: the station of which activity to monitor
 * @old_state: station state before the change
 * @new_state: station state after the change; the period starts on
 *	ASSOC -> AUTHORIZED and stops on ASSOC -> AUTH
 *
 * Return: 0.
 */
int nrc_sta_h_bss_max_idle_period(struct ieee80211_hw *hw,
				  struct ieee80211_vif *vif,
				  struct ieee80211_sta *sta,
				  enum ieee80211_sta_state old_state,
				  enum ieee80211_sta_state new_state)
{
	struct nrc_vif *i_vif = NULL;
	struct nrc_sta *i_sta = NULL;
	struct nrc *nw = NULL;
	u64 timeout_ms = 0;
	u32 max_idle_period = 0;
	int idle_offset = 0;

	/* Initialize nw first */
	if (vif == NULL) {
		DBG_MAC("%s vif is NULL", __func__);
		return 0;
	} else {
		i_vif = to_i_vif(vif);
		nw = i_vif->nw;
	}

	if (sta == NULL) {
		if (!nw->params->enable_beacon_bypass)
			DBG_MAC("%s rx->sta is NULL", __func__);
		return 0;
	} else {
		i_sta = to_i_sta(sta);
	}

	if (vif->type != NL80211_IFTYPE_AP &&
#if IS_ENABLED(CONFIG_NRC7394_IBSS)
	    vif->type != NL80211_IFTYPE_ADHOC &&
#endif
	    vif->type != NL80211_IFTYPE_STATION) {
		DBG_MAC("%s STA_TYPE(%d) is not neither AP or STA", __func__,
			vif->type);
		return 0;
	}

#define state_changed(old, new) \
	(old_state == IEEE80211_STA_##old && new_state == IEEE80211_STA_##new)

	if (state_changed(ASSOC, AUTH)) {
		/* The keep-alive may not have started (e.g. TWT); stop is safe */
		if (vif->type == NL80211_IFTYPE_STATION) {
			DBG_MAC("STA(%pM) deauth. Stop bss_max_idle timer(%lu)",
				sta->addr, i_sta->max_idle.idle_period);
			nrc_max_idle_timer_stop(i_vif);
			i_sta->max_idle.idle_period = 0;
		}
		return 0;
	} else if (!state_changed(ASSOC, AUTHORIZED)) {
		return 0;
	}

	/* old_state == ASSOC && new_state == ATHORIZED */

	max_idle_period = i_sta->max_idle.period;

	if (vif->type == NL80211_IFTYPE_STATION) {
		if (nw->twt_sched) {
			DBG_MAC("%s: TWT takes over keep-alive from driver",
				__func__);
			return 0;
		}
	}

	if (max_idle_period == 0) {
		DBG_MAC("[%s] max_idle_period is 0", __func__);
		return 0;
	}

	/* Extended BSS Max Idle Period */
	if (nrc_mac_is_s1g(nw->hdev)) {
		u8 usf = (max_idle_period >> 14) & 0x3;
		max_idle_period &= ~0xc000;
		max_idle_period *= nrc_usf_to_sf(usf);
		DBG_MAC("%s: origin(16bit):0x%x [unscaled interval(14bit):%u, usf(2bit):%d] => total(%u x 1024 ms)",
			__func__, i_sta->max_idle.period,
			(i_sta->max_idle.period & ~0xc000), usf,
			max_idle_period);
	} else {
		DBG_MAC("%s: max_idle_period=%d ms", __func__,
			max_idle_period * 1024);
	}

	if (nw->params->bss_max_idle_offset < 0 &&
	    max_idle_period * 1024 <= (-1 * nw->params->bss_max_idle_offset)) {
		DBG_MAC("%s: invalid max_idle_period_offset(%d ms)", __func__,
			nw->params->bss_max_idle_offset);
		nw->params->bss_max_idle_offset = 0;
	}

	/* Start STA inactivity monitoring */
	if (vif->type == NL80211_IFTYPE_STATION) {
		/* STA should send keep-alive frame before bss max idle timer on AP expires */
		if (nw->params->bss_max_idle_offset == 0) {
			if (max_idle_period > 2)
				idle_offset = -768; //768ms
			else
				idle_offset =
					-100; //100ms (if max idle period <= 2)
		} else {
			idle_offset = nw->params->bss_max_idle_offset;
		}
	} else {
		/* AP: offset is only used for add margin (only plus) */
		if (nw->params->bss_max_idle_offset > 0)
			idle_offset = nw->params->bss_max_idle_offset;
	}

	timeout_ms = (u64)max_idle_period * 1024 + (u64)idle_offset;
	if (timeout_ms < 924) {
		/* min = bss_max_idle - margin (100ms) = 924ms for safty
		(BSS_MAX_IDLE MIN = 1 * 1000TU =1024ms) */
		DBG_MAC("bss max idle is set as min (924ms)");
		timeout_ms = 924;
	}

	if (vif->type == NL80211_IFTYPE_STATION) {
		DBG_MAC("%s: vif(%d) Start STA bss_max_idle timer", __func__,
			i_vif->index);

		/* Save jiffies (msecs_to_jiffies(max_idle_period * 1024ms(1000TU) + idle_offset) */
		if (timeout_ms > __UINT32_MAX__)
			/* msecs_to_jiffies param max value is uint32 -> max send keep alive period is 124 days(max jiffies).*/
			timeout_ms = __UINT32_MAX__;

		i_sta->max_idle.idle_period = msecs_to_jiffies(timeout_ms);
		max_idle_timer_start(i_vif, i_sta->max_idle.idle_period);
	}

	DBG_MAC("%s: associated[%pM], timer (%lu %s)", __func__, sta->addr,
		i_sta->max_idle.idle_period,
		vif->type == NL80211_IFTYPE_STATION ? "jiffies" : "sec");

	return 0;
}

int nrc_tx_h_bss_max_idle_period(struct nrc_trx_data *tx)
{
	struct nrc_vif *i_vif = NULL;
	struct nrc_sta *i_sta = NULL;
	struct bss_max_idle_period_ie *ie;
	struct ieee80211_hdr *mh = (void *)tx->skb->data;
	__le16 fc = mh->frame_control;

	/* Handle TX (Re)Assoc REQ (STA) and TX (Re)Assoc RESP (AP) */
	if (!ieee80211_is_assoc_resp(fc) && !ieee80211_is_reassoc_resp(fc) &&
	    !ieee80211_is_assoc_req(fc) && !ieee80211_is_reassoc_req(fc))
		return 0;

	if (tx->vif == NULL) {
		DBG_MAC("%s tx->vif is NULL", __func__);
		return 0;
	} else {
		i_vif = to_i_vif(tx->vif);
	}

	if (tx->sta) {
		i_sta = to_i_sta(tx->sta);
		if (!i_sta) {
			DBG_MAC("%s i_sta is NULL", __func__);
			return 0;
		}
	} else {
		DBG_MAC("%s sta is NULL", __func__);
		return 0;
	}

	ie = (void *)find_bss_max_idle_ie(tx->skb);

	if (ie) {
		/*
		 * hostapd itself put a BSS Max Idle Period element into this
		 * (re)association response. hostapd does that only when it is
		 * built with its own build option CONFIG_WNM (a hostapd .config
		 * setting, not a kernel or driver symbol; it defines
		 * CONFIG_WNM_AP) and hostapd.conf sets a non-zero
		 * ap_max_inactivity. The BSS max idle value then belongs to
		 * hostapd, so the driver turns off its own max idle
		 * monitoring for this VIF and station.
		 */
		DBG_MAC("%s: BSS_MAX_IDLE_PERIOD IE exists but hostapd will handle the value",
			__func__);
		i_vif->max_idle_period = 0;
		if (i_sta) {
			i_sta->max_idle.idle_period = 0;
			i_sta->max_idle.period = 0;
		}

		goto out;
	}

	if (tx->vif->type == NL80211_IFTYPE_STATION ||
	    (tx->vif->type == NL80211_IFTYPE_AP && i_vif->max_idle_period == 0))
		return 0;

	/* Add Extended BSS Max Idle Period IE */
	ie = (void *)nrc_append_ie(tx->skb, WLAN_EID_BSS_MAX_IDLE_PERIOD,
					 3);
	if (!ie) {
		DBG_MAC("%s: failed to add BSS_MAX_IDLE_PERIOD IE", __func__);
		if (i_sta)
			i_sta->max_idle.period = 0;
		goto out;
	}

	ie->max_idle_period = i_sta->max_idle.period;
	ie->idle_option = i_sta->max_idle.options;

out:
	DBG_MAC("%s: %s, max_idle_period(16bit)=%u", __func__,
		ieee80211_is_assoc_req(fc)   ? "AssocReq" :
		ieee80211_is_reassoc_req(fc) ? "ReAssocReq" :
		ieee80211_is_assoc_resp(fc)  ? "AssocResp" :
					       "ReAssocResp",
		ie->max_idle_period);

	return 0;
}

#define EXTRA_TIMEOUT 1 /* 1 sec for delaying timeout */

/**
 * nrc_rx_h_bss_max_idle_period() - bss max idle period rx handler
 * @rx: received frame and its context
 *
 * This function handles (Re)Assoc. Req. and (Re)Assoc. Resp
 * frames depending on vif type.
 *
 * Return: 0 (the frame always continues).
 */
int nrc_rx_h_bss_max_idle_period(struct nrc_trx_data *rx)
{
	struct ieee80211_hdr *mh = (void *)rx->skb->data;
	__le16 fc = mh->frame_control;
	struct nrc_sta *i_sta = NULL;
	struct nrc_vif *i_vif = NULL;
	struct bss_max_idle_period_ie *ie;

	if (rx->sta == NULL) {
		if (!rx->nw->params->enable_beacon_bypass)
			DBG_MAC("%s rx->sta is NULL", __func__);
		return 0;
	} else {
		i_sta = to_i_sta(rx->sta);
	}

	if (rx->vif == NULL) {
		DBG_MAC("%s rx->vif is NULL", __func__);
		return 0;
	} else {
		i_vif = to_i_vif(rx->vif);
	}

	/* AP updates bss_max_idle timer whenever receiving qos null data from STA*/
	if (rx->vif->type == NL80211_IFTYPE_AP && i_sta->max_idle.period > 0 &&
	    ieee80211_is_data(fc)) {
		if (i_sta->max_idle.sta_idle_timer > 0) {
			i_sta->max_idle.timeout_cnt = 0;
			i_sta->max_idle.sta_idle_timer =
				i_sta->max_idle.idle_period + EXTRA_TIMEOUT;
		}
		return 0;
	}

	/* Handle RX (Re)Assoc RESP (STA) and RX (Re)Assoc REQ (AP) */
	if (!ieee80211_is_assoc_resp(fc) && !ieee80211_is_reassoc_resp(fc) &&
	    !ieee80211_is_assoc_req(fc) && !ieee80211_is_reassoc_req(fc))
		return 0;

	/* The DA read below needs a full 3-address header */
	if (rx->skb->len < sizeof(struct ieee80211_hdr_3addr))
		return 0;

	if (!ether_addr_equal(ieee80211_get_DA(mh), rx->vif->addr))
		return 0; /* @rx->skb not destined to @rx->vif */

	/* Find BSS Max Idle Element and Save fields in i_sta->max_idle.period and options */
	ie = (struct bss_max_idle_period_ie *)find_bss_max_idle_ie(rx->skb);
	if (ie) {
		if (rx->vif->type == NL80211_IFTYPE_AP) {
			DBG_MAC("IE exist, period from vif %u",
				i_vif->max_idle_period);
		} else {
			if (ie->max_idle_period != 0) {
				i_sta->max_idle.period = ie->max_idle_period;
				i_sta->max_idle.options = ie->idle_option;
			} else {
				/* An case that can never happen */
				DBG_MAC("%s: max_idle_period is zero in IE, no set!!!",
					__FUNCTION__);
			}
		}
	} else {
		if (rx->vif->type == NL80211_IFTYPE_AP) {
			DBG_MAC("IE not exist, period from vif %u",
				i_vif->max_idle_period);
		} else {
			i_sta->max_idle.period = 0;
			i_sta->max_idle.options = 0;
		}
	}

	DBG_MAC("%s: %s, bss_max_idle_period(16bit)=%u", __func__,
		ieee80211_is_assoc_req(fc)   ? "AssocReq" :
		ieee80211_is_reassoc_req(fc) ? "ReAssocReq" :
		ieee80211_is_assoc_resp(fc)  ? "AssocResp" :
					       "ReAssocResp",
		i_sta->max_idle.period);

	return 0;
}
