// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * Extension point of nrc_wlan; the contract is in nrc-wlan-ext-api.h.
 * Implementation: ext_lock serialises registration and device up/down and
 * runs attach()/detach(); ext_srcu covers the event calls.
 */

#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/srcu.h>

#include "nrc-debug.h"
#include "nrc-hal-core-interface.h"
#include "nrc-mac80211.h"
#include "nrc-wlan-ext-api.h"
#include "nrc-wlan-ext.h"

static DEFINE_MUTEX(ext_lock);	/* serialises the state below */
static const struct nrc_wlan_ext_ops *ext_ops;	/* registered extension */
static struct nrc *ext_nw;	/* device that is up */
/* ext_ops while attached (set and cleared under ext_lock), for the events */
static const struct nrc_wlan_ext_ops __rcu *ext_live;
DEFINE_STATIC_SRCU(ext_srcu);

/* Attach the registered extension to the device that is up, if both exist */
static int ext_attach_locked(void)
{
	int ret;

	lockdep_assert_held(&ext_lock);
	if (!ext_ops || !ext_nw || rcu_access_pointer(ext_live))
		return 0;

	ret = ext_ops->attach(ext_nw);
	if (ret) {
		ERR("extension attach failed: ret=%d", ret);
		return ret;
	}
	rcu_assign_pointer(ext_live, ext_ops);
	return 0;
}

/* Stop the event calls, wait for those in flight, then detach */
static void ext_detach_locked(void)
{
	lockdep_assert_held(&ext_lock);
	if (!rcu_access_pointer(ext_live))
		return;

	RCU_INIT_POINTER(ext_live, NULL);
	synchronize_srcu(&ext_srcu);
	ext_ops->detach(ext_nw);
}

/**
 * nrc_wlan_register_ext - register the extension of nrc_wlan
 * @ops: its ops, all of them
 *
 * Attaches the device that is already up, if any.
 *
 * Return: 0, -EINVAL for missing ops, -EBUSY if an extension is registered,
 * or the error of attach()
 */
int nrc_wlan_register_ext(const struct nrc_wlan_ext_ops *ops)
{
	int ret;

	if (!ops || !ops->attach || !ops->detach || !ops->log_rx ||
	    !ops->dcs_switch || !ops->chmgr_relay || !ops->recovery)
		return -EINVAL;

	mutex_lock(&ext_lock);
	if (ext_ops) {
		mutex_unlock(&ext_lock);
		return -EBUSY;
	}
	ext_ops = ops;
	ret = ext_attach_locked();
	if (ret)
		ext_ops = NULL;
	mutex_unlock(&ext_lock);
	return ret;
}
EXPORT_SYMBOL(nrc_wlan_register_ext);

/**
 * nrc_wlan_unregister_ext - unregister the extension of nrc_wlan
 * @ops: the ops given to nrc_wlan_register_ext()
 *
 * Detaches the device first. Must not be called from an event op.
 */
void nrc_wlan_unregister_ext(const struct nrc_wlan_ext_ops *ops)
{
	mutex_lock(&ext_lock);
	if (ext_ops != ops) {
		mutex_unlock(&ext_lock);
		ERR("extension unregister: ops not registered");
		return;
	}
	ext_detach_locked();
	ext_ops = NULL;
	mutex_unlock(&ext_lock);
}
EXPORT_SYMBOL(nrc_wlan_unregister_ext);

/**
 * nrc_wlan_notify_ext_up - the device is up: attach the extension
 * @nw: the device
 *
 * The device works without its extension: a failed attach() is logged and
 * the extension stays unattached until the next bring-up.
 */
void nrc_wlan_notify_ext_up(struct nrc *nw)
{
	mutex_lock(&ext_lock);
	if (ext_nw && ext_nw != nw) {
		mutex_unlock(&ext_lock);
		ERR("extension: device up while another is up");
		return;
	}
	ext_nw = nw;
	ext_attach_locked();
	mutex_unlock(&ext_lock);
}

/**
 * nrc_wlan_notify_ext_down - the device goes down: detach the extension
 * @nw: the device given to nrc_wlan_notify_ext_up()
 */
void nrc_wlan_notify_ext_down(struct nrc *nw)
{
	mutex_lock(&ext_lock);
	if (ext_nw == nw) {
		ext_detach_locked();
		ext_nw = NULL;
	}
	mutex_unlock(&ext_lock);
}

/* The attached extension's ops for an event call, NULL if none; ext_put() after */
static const struct nrc_wlan_ext_ops *ext_get(int *idx)
{
	*idx = srcu_read_lock(&ext_srcu);
	return srcu_dereference(ext_live, &ext_srcu);
}

static void ext_put(int idx)
{
	srcu_read_unlock(&ext_srcu, idx);
}

void nrc_wlan_notify_ext_log_rx(struct nrc *nw, struct sk_buff *skb,
				u8 subtype)
{
	const struct nrc_wlan_ext_ops *ops;
	int idx;

	ops = ext_get(&idx);
	if (ops)
		ops->log_rx(nw, skb, subtype);
	else
		NRC_SKB_TRACK_FREE(nw->hdev, skb, HIF_TYPE_WIM, true, false);
	ext_put(idx);
}

void nrc_wlan_notify_ext_dcs_switch(struct nrc *nw, u16 channel, u16 vif)
{
	const struct nrc_wlan_ext_ops *ops;
	int idx;

	ops = ext_get(&idx);
	if (ops)
		ops->dcs_switch(nw, channel, vif);
	ext_put(idx);
}

void nrc_wlan_notify_ext_chmgr_relay(struct nrc *nw, const u8 *mac)
{
	const struct nrc_wlan_ext_ops *ops;
	int idx;

	ops = ext_get(&idx);
	if (ops)
		ops->chmgr_relay(nw, mac);
	ext_put(idx);
}

void nrc_wlan_notify_ext_recovery(struct nrc *nw)
{
	const struct nrc_wlan_ext_ops *ops;
	int idx;

	ops = ext_get(&idx);
	if (ops)
		ops->recovery(nw);
	ext_put(idx);
}

/*
 * Services for the extension that act on mac80211 objects (stations, the
 * interfaces, frames): the extension never calls mac80211 itself.
 */

struct ext_ba_req {
	const u8 *addr;
	u8 tid;
	bool start;
	bool done;
};

/* A station interface: its AP (if @addr is given, only that AP); an AP: @addr */
static struct ieee80211_sta *ext_find_peer(struct ieee80211_vif *vif,
					   const u8 *addr)
{
	if (vif->type == NL80211_IFTYPE_STATION) {
#ifdef NRC_USE_VIF_CFG
		if (!vif->cfg.assoc)
#else
		if (!vif->bss_conf.assoc)
#endif
			return NULL;
		if (addr && !ether_addr_equal(addr, vif->bss_conf.bssid))
			return NULL;
		return ieee80211_find_sta(vif, vif->bss_conf.bssid);
	}
	return addr ? ieee80211_find_sta(vif, addr) : NULL;
}

static void ext_ba_iter(void *data, u8 *mac, struct ieee80211_vif *vif)
{
	struct ext_ba_req *r = data;
	struct ieee80211_sta *sta;

	rcu_read_lock();
	sta = ext_find_peer(vif, r->addr);
	if (sta) {
		if (r->start)
			ieee80211_start_tx_ba_session(sta, r->tid, 0);
		else
			ieee80211_stop_tx_ba_session(sta, r->tid);
		r->done = true;
	}
	rcu_read_unlock();
}

/**
 * nrc_wlan_tx_ba_session - start or stop a TX block ack session on every
 * active interface: with its AP on a station interface, with @addr on an AP
 * @nw: the device
 * @addr: the peer (a station interface: only this AP; NULL: any AP)
 * @tid: traffic ID
 * @start: true to start (send ADDBA), false to stop (send DELBA)
 *
 * Return: whether a session was started or stopped on some interface
 */
bool nrc_wlan_tx_ba_session(struct nrc *nw, const u8 *addr, u8 tid,
			    bool start)
{
	struct ext_ba_req r = { .addr = addr, .tid = tid, .start = start };

	ieee80211_iterate_active_interfaces(nw->hw, 0, ext_ba_iter, &r);
	return r.done;
}
EXPORT_SYMBOL(nrc_wlan_tx_ba_session);

#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
static struct ieee80211_chanctx_conf *ext_vif_chanctx(struct ieee80211_vif *vif)
{
#ifdef NRC_USE_BSS_CHAN_CONF
	return rcu_dereference(vif->bss_conf.chanctx_conf);
#else
	return rcu_dereference(vif->chanctx_conf);
#endif
}

/**
 * nrc_wlan_send_null_data - send a null data frame from the first interface
 * to its peer (a keep-alive, certification test)
 * @nw: the device
 *
 * Return: 0, -ENOENT without an interface, a channel or the frame
 */
int nrc_wlan_send_null_data(struct nrc *nw)
{
	struct ieee80211_vif *vif = nw->vif[0];
	struct ieee80211_chanctx_conf *chanctx_conf;
	struct ieee80211_sta *sta;
	struct sk_buff *b;
	int ret = -ENOENT;

	if (!vif)
		return -ENOENT;

	rcu_read_lock();
	sta = ieee80211_find_sta(vif, vif->bss_conf.bssid);
#if KERNEL_VERSION(6, 1, 0) <= LINUX_VERSION_CODE
	b = ieee80211_nullfunc_get(nw->hw, vif, vif->bss_conf.link_id, false);
#else
	b = ieee80211_nullfunc_get(nw->hw, vif, false);
#endif
	if (!b)
		goto unlock;
	/* Track FRAME SKB allocation (TX path) */
	NRC_SKB_TRACK_ALLOC(nw->hdev, b, HIF_TYPE_FRAME, false, false);
	skb_set_queue_mapping(b, IEEE80211_AC_VO);
	chanctx_conf = ext_vif_chanctx(vif);
	if (!chanctx_conf ||
	    !ieee80211_tx_prepare_skb(nw->hw, vif, b,
				      chanctx_conf->def.chan->band, NULL))
		goto free;
	nrc_hal_ops_xmit_wlan_frame(hw_vifindex(vif), sta ? sta->aid : 0, b);
	ret = 0;
	goto unlock;
free:
	NRC_SKB_TRACK_FREE(nw->hdev, b, HIF_TYPE_FRAME, false, false);
unlock:
	rcu_read_unlock();
	return ret;
}
EXPORT_SYMBOL(nrc_wlan_send_null_data);

struct ext_mmic_req {
	struct nrc *nw;
	const u8 *addr;
	bool done;
};

static void ext_mmic_iter(void *data, u8 *mac, struct ieee80211_vif *vif)
{
	struct ext_mmic_req *r = data;
	struct ieee80211_chanctx_conf *chan;
	struct ieee80211_rx_status *rx_status;
	struct ieee80211_hdr *hdr;
	struct sk_buff *skb;

	if (vif->type != NL80211_IFTYPE_STATION)
		return;

	rcu_read_lock();
	if (!ext_find_peer(vif, r->addr))
		goto out;

	skb = dev_alloc_skb(1000);
	if (!skb)
		goto out;
	/* Track FRAME SKB allocation (RX path) */
	NRC_SKB_TRACK_ALLOC(r->nw->hdev, skb, HIF_TYPE_FRAME, true, false);

	/* Zeroed: a stale seq_ctrl fragment number would make mac80211 drop it */
	hdr = skb_put_zero(skb, sizeof(*hdr));
	skb_put_zero(skb, 500);
	hdr->frame_control = cpu_to_le16(IEEE80211_FTYPE_DATA |
					 IEEE80211_STYPE_DATA |
					 IEEE80211_FCTL_FROMDS);
	ether_addr_copy(hdr->addr1, mac);
	ether_addr_copy(hdr->addr2, vif->bss_conf.bssid);
	ether_addr_copy(hdr->addr3, vif->bss_conf.bssid);

	rx_status = IEEE80211_SKB_RXCB(skb);
	chan = ext_vif_chanctx(vif);
	if (!chan) {
		NRC_SKB_TRACK_FREE(r->nw->hdev, skb, HIF_TYPE_FRAME, true,
				   false);
		goto out;
	}
	rx_status->freq = chan->def.chan->center_freq;
	rx_status->band = chan->def.chan->band;
	rx_status->flag = (RX_FLAG_DECRYPTED | RX_FLAG_MMIC_STRIPPED |
			   RX_FLAG_MMIC_ERROR);

	nrc_mac_rx_deliver(r->nw, skb);
	r->done = true;
out:
	rcu_read_unlock();
}

/**
 * nrc_wlan_inject_mmic_failure - hand mac80211 a received data frame flagged
 * with a Michael MIC failure on every associated station interface (test)
 * @nw: the device
 * @addr: only the interface whose AP this is (NULL: any)
 *
 * Return: whether a frame was injected
 */
bool nrc_wlan_inject_mmic_failure(struct nrc *nw, const u8 *addr)
{
	struct ext_mmic_req r = { .nw = nw, .addr = addr };

	ieee80211_iterate_active_interfaces(nw->hw, 0, ext_mmic_iter, &r);
	return r.done;
}
EXPORT_SYMBOL(nrc_wlan_inject_mmic_failure);
#endif /* CONFIG_NRC7394_DEBUG */
