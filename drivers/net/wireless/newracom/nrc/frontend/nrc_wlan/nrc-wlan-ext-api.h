/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * Extension point of nrc_wlan for its sub-module nrc_wlan_ext (the private
 * generic netlink interface). nrc_wlan owns this interface; the extension
 * registers its ops once and nrc_wlan calls attach() for the device it brings
 * up and detach() before it takes that device down. The event ops run only
 * between a successful attach() and the start of detach(); detach() runs after
 * every event call in flight has returned.
 */

#ifndef _NRC_WLAN_EXT_API_H_
#define _NRC_WLAN_EXT_API_H_

#include <linux/types.h>

struct nrc;
struct sk_buff;

/**
 * struct nrc_wlan_ext_ops - what nrc_wlan calls in its extension (all required)
 * @attach: the device @nw is up; called once per bring-up, in process
 *	context, under the lock of the extension point (no rtnl, wiphy or
 *	netlink lock). On a failure the device runs without the extension.
 * @detach: the device @nw goes down; undo attach(). No event op runs any more.
 * @log_rx: firmware log frame (HIF_TYPE_LOG) of HIF subtype @subtype; the op
 *	owns @skb and frees it on every path.
 * @dcs_switch: firmware asks for a DCS switch to @channel on vif @vif.
 * @chmgr_relay: a relay station @mac joined below this device.
 * @recovery: the core started a firmware recovery.
 *
 * detach() may wait for the extension's own handlers in flight (a netlink
 * request); those handlers must not register or unregister the extension.
 */
struct nrc_wlan_ext_ops {
	int (*attach)(struct nrc *nw);
	void (*detach)(struct nrc *nw);
	void (*log_rx)(struct nrc *nw, struct sk_buff *skb, u8 subtype);
	void (*dcs_switch)(struct nrc *nw, u16 channel, u16 vif);
	void (*chmgr_relay)(struct nrc *nw, const u8 *mac);
	void (*recovery)(struct nrc *nw);
};

int nrc_wlan_register_ext(const struct nrc_wlan_ext_ops *ops);
void nrc_wlan_unregister_ext(const struct nrc_wlan_ext_ops *ops);

/* mac80211 services for the extension (it does not call mac80211 itself) */
bool nrc_wlan_tx_ba_session(struct nrc *nw, const u8 *addr, u8 tid,
			    bool start);
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
int nrc_wlan_send_null_data(struct nrc *nw);
bool nrc_wlan_inject_mmic_failure(struct nrc *nw, const u8 *addr);
#endif

#endif /* _NRC_WLAN_EXT_API_H_ */
