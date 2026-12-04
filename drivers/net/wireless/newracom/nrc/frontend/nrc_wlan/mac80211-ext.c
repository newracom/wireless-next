// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */
/* Linux kernel headers */
#include <linux/list.h>
#include <linux/spinlock.h>

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers */
#include "mac80211-ext.h"
#include "nrc-mac80211.h"

/**
 * nrc_find_all_sta() - finds a sta which has not been uploaded.
 *
 * @vif: pointers to vif currently being searched against.
 * @addr: sta address
 *
 * This is an extension to ieee80211_find_sta() which only returns
 * 'uploaded' sta. This function searches for all sta that the driver
 * has seen.
 *
 * NOTE:
 * - This function should be called under RCU lock, and the resulting
 *   pointer is only valid under RCU lock as well.
 *
 * Return: the station, or NULL if none matches @addr.
 */
struct ieee80211_sta *nrc_find_all_sta(struct ieee80211_vif *vif,
				       u8 *addr)
{
	struct ieee80211_sta *sta;
	struct nrc_vif *i_vif = to_i_vif(vif);
	struct nrc_sta *i_sta = NULL, *tmp = NULL;
	unsigned long flags;

	/* First find the 'uploaded' sta */
	sta = ieee80211_find_sta(vif, addr);
	if (sta)
		return sta;

	spin_lock_irqsave(&i_vif->preassoc_sta_lock, flags);

	list_for_each_entry_safe(i_sta, tmp, &i_vif->preassoc_sta_list, list)
	{
		sta = to_ieee80211_sta(i_sta);

		if (ether_addr_equal(sta->addr, addr))
			goto out;
	}

	sta = NULL;
out:
	spin_unlock_irqrestore(&i_vif->preassoc_sta_lock, flags);

	return sta;
}

u8 *nrc_append_ie(struct sk_buff *skb, u8 eid, u8 len)
{
	u8 *pos;

	if (skb_tailroom(skb) < len + 2)
		return NULL;

	pos = skb_put(skb, len + 2);
	*pos++ = eid;
	*pos++ = len;

	return pos;
}

struct sk_buff *nrc_deauth_get(struct ieee80211_hw *hw, u8 *da, u8 *sa,
			       u8 *bssid, __le16 reason,
			       struct ieee80211_sta *sta, bool tosta)
{
	struct nrc *nw = hw->priv;
	struct sk_buff *skb;
	struct ieee80211_mgmt *deauth;
	struct ieee80211_rx_status *status;
	struct nrc_sta *i_sta = NULL;
	struct ieee80211_tx_info *txi;

	__le16 fc;
	u32 ccmp_mic_len = 0;
	u16 *reason_code;
	u8 ccmp_hdr[8] = {0xfe, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00, 0x00};

	if (nw == NULL || (tosta && sta == NULL))
		return NULL;

	if (sta) {
		i_sta = to_i_sta(sta);
	}
	{
		u32 cipher_pw = (i_sta && i_sta->vif) ?
					to_i_vif(i_sta->vif)->cipher_pairwise :
					0;
		DBG_MAC("%s: cipher_pairwise:%d", __func__, cipher_pw);
		if (cipher_pw == WLAN_CIPHER_SUITE_AES_CMAC && i_sta &&
		    i_sta->state == IEEE80211_STA_AUTHORIZED) {
			/* PMF Handling */
			if (tosta)
				ccmp_mic_len =
					8; /* only need CCMP hdr. MIC will appended on Target */
			else
				ccmp_mic_len = 16; /* need CCMP + MIC hdr */
		}
	}

	DBG_MAC("%s: ccmp_mic_len:%d", __func__, ccmp_mic_len);

	/* Normal Deauth (TRX) : MAC HDR (24B) + REASON(2B)
	  PMF Deauth (RX): MAC HDR (24B) + CCMP(8B) + REASON(2B) + MIC (8B)
	  PMF Deauth (TX): MAC HDR (24B) + CCMP(8B) + REASON(2B) */
	skb = dev_alloc_skb(hw->extra_tx_headroom + 26 + ccmp_mic_len);
	if (!skb) {
		DBG_MAC("%s: deauth skb allocation failed for %pM", __func__, da);
		return NULL;
	}
	/* Track FRAME SKB allocation (TX/RX path) for deauth frame */
	NRC_SKB_TRACK_ALLOC(nw->hdev, skb, HIF_TYPE_FRAME, !tosta, false);

	skb_reserve(skb, hw->extra_tx_headroom);

	deauth = (struct ieee80211_mgmt *)skb_put(skb, 26 + ccmp_mic_len);
	memset(deauth, 0, 26 + ccmp_mic_len);

	deauth->frame_control =
		cpu_to_le16(IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH);

	if (ccmp_mic_len) {
		/* add protected bit in FC for PMF */
		deauth->frame_control |= cpu_to_le16(IEEE80211_FCTL_PROTECTED);
	}

	ether_addr_copy(deauth->da, da);
	ether_addr_copy(deauth->sa, sa);
	ether_addr_copy(deauth->bssid, bssid);

	fc = deauth->frame_control;
	if (ieee80211_has_protected(fc)) {
		memcpy((u8 *)(((u8 *)deauth) + 24), ccmp_hdr, 8);
		reason_code = (u16 *)(((u8 *)deauth) + 32);
		*reason_code = reason;

		if (tosta) {
			/* The caller holds RCU through TX submission. */
			txi = IEEE80211_SKB_CB(skb);
			txi->control.hw_key = rcu_dereference(i_sta->ptk);
			if (!txi->control.hw_key) {
				DBG_MAC("%s: no PTK for protected deauth to %pM",
					__func__, da);
				dev_kfree_skb(skb);
				return NULL;
			}
			goto complete;
		}
	} else {
		deauth->u.deauth.reason_code = reason;
	}

	/**
	 * The flags should be set not only in case of sending deauth frame to
	 * the mac80211 of AP but also SW encryption is used.
	 */
	status = IEEE80211_SKB_RXCB(skb);
	status->flag |= RX_FLAG_DECRYPTED;
	status->flag |= RX_FLAG_MMIC_STRIPPED;
	status->flag |= RX_FLAG_PN_VALIDATED;

complete:

	return skb;
}

/**
 * nrc_iterate_active_netdev - iterate active net_device
 * @hw: the hardware
 * @iterator: called for each running net_device of @hw
 * @data: passed to @iterator
 */
void nrc_iterate_active_netdev(struct ieee80211_hw *hw,
			       void (*iterator)(void *data,
						struct net_device *dev),
			       void *data)
{
	struct net_device *dev = NULL;

	for_each_netdev_rcu(wiphy_net(hw->wiphy), dev)
	{
		if (dev->dev.parent != wiphy_dev(hw->wiphy) ||
		    !netif_running(dev))
			continue;

		iterator(data, dev);
	}
}
