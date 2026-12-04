/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC HIF Header - HAL Core HIF interface
 */

#ifndef _HIF_H_
#define _HIF_H_

#include <linux/skbuff.h>

/* HIF header checksum calculation: XOR of type and length bytes.
 * The common nrc-hif.h keeps an identical definition for the frontend;
 * guard against including both. */
#ifndef HIF_HEADER_CALC_CHECKSUM
#define HIF_HEADER_CALC_CHECKSUM(type, length) \
	((uint8_t)((type) ^ ((length) & 0xFF) ^ (((length) >> 8) & 0xFF)))
#endif

/* Forward declarations */
struct nrc_hif_device;
struct nrc;
struct ieee80211_vif;
struct ieee80211_sta;

/* HIF Device Management Functions */
struct nrc_hif_device *nrc_hif_alloc(struct device *dev, void *priv,
				     struct nrc_hif_ops *ops);
void nrc_hif_free(struct nrc_hif_device *hdev);
void nrc_hif_reset_slot_credit(void);
void nrc_hif_dump_slot_credit(const char *tag);
void nrc_hif_free_skb(struct nrc_hif_device *hdev, struct sk_buff *skb);

/* HAL Operations Functions (not direct HIF ops) */
int nrc_hal_start(void);
int nrc_hal_stop(struct nrc_hif_device *hdev);
int nrc_hal_claim_wake_line(struct nrc_hif_device *hdev);

/* HIF Queue Management Functions */
int nrc_hif_enqueue_skb(struct nrc_hif_device *hdev, struct sk_buff *skb);
int nrc_hif_enqueue_mcp_skb(struct nrc_hif_device *hdev, struct sk_buff *skb);

/* WLAN frontend transmit function */
int nrc_xmit_wlan_frame(s8 vif_index, u16 aid, struct sk_buff *skb);
int nrc_xmit_injected_frame(struct ieee80211_vif *vif,
			    struct ieee80211_sta *sta, struct sk_buff *skb);

/* MCP frontend transmit function */
int nrc_xmit_mcp_frame(int subtype, struct sk_buff *skb,
		       bool hif_header_included);

/* HIF WIM Functions */
int nrc_xmit_wim_request(struct sk_buff *skb);

/* HIF Slot Management Functions */
void nrc_hif_set_slot_index(struct nrc_hif_device *hdev, int slot_type,
			    int index_type, int value);
void nrc_hif_inc_slot_index(struct nrc_hif_device *hdev, int slot_type,
			    int index_type);

#endif /* _HIF_H_ */
