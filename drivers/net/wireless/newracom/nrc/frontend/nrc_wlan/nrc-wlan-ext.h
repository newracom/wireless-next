/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * nrc_wlan side of the extension point (nrc-wlan-ext-api.h): device bring-up
 * and take-down, and the events nrc_wlan passes to the extension. Without
 * the extension (Kconfig NRC7394_WLAN_EXT off) these do nothing; a log frame
 * is freed here.
 */

#ifndef _NRC_WLAN_EXT_H_
#define _NRC_WLAN_EXT_H_

#include <linux/skbuff.h>

#include "nrc.h"
#include "nrc-hif.h"

/*
 * Export of an nrc_wlan function only the extension uses: none without the
 * extension
 */
#if IS_ENABLED(CONFIG_NRC7394_WLAN_EXT)
#define EXPORT_SYMBOL_IF_WLAN_EXT(sym) EXPORT_SYMBOL(sym)
#else
#define EXPORT_SYMBOL_IF_WLAN_EXT(sym)
#endif

#if IS_ENABLED(CONFIG_NRC7394_WLAN_EXT)
void nrc_wlan_notify_ext_up(struct nrc *nw);
void nrc_wlan_notify_ext_down(struct nrc *nw);
void nrc_wlan_notify_ext_log_rx(struct nrc *nw, struct sk_buff *skb,
				u8 subtype);
void nrc_wlan_notify_ext_dcs_switch(struct nrc *nw, u16 channel, u16 vif);
void nrc_wlan_notify_ext_chmgr_relay(struct nrc *nw, const u8 *mac);
void nrc_wlan_notify_ext_recovery(struct nrc *nw);
#else
static inline void nrc_wlan_notify_ext_up(struct nrc *nw)
{
}

static inline void nrc_wlan_notify_ext_down(struct nrc *nw)
{
}

static inline void nrc_wlan_notify_ext_log_rx(struct nrc *nw,
					      struct sk_buff *skb, u8 subtype)
{
	NRC_SKB_TRACK_FREE(nw->hdev, skb, HIF_TYPE_WIM, true, false);
}

static inline void nrc_wlan_notify_ext_dcs_switch(struct nrc *nw,
						  u16 channel, u16 vif)
{
}

static inline void nrc_wlan_notify_ext_chmgr_relay(struct nrc *nw,
						   const u8 *mac)
{
}

static inline void nrc_wlan_notify_ext_recovery(struct nrc *nw)
{
}
#endif

#endif /* _NRC_WLAN_EXT_H_ */
