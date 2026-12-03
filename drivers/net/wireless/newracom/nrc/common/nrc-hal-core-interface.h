/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC HAL Core Interface - Frontend modules use these APIs to access HAL
 */

#ifndef _NRC_HAL_CORE_INTERFACE_H
#define _NRC_HAL_CORE_INTERFACE_H

#include <linux/module.h>
#include <linux/netdevice.h>
#include <linux/skbuff.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/stddef.h>
#include "nrc-debug-common.h"
#include "nrc-ps-common.h"

/* Forward declarations */
struct ieee80211_vif;
struct ieee80211_sta;
struct cfg80211_wowlan;
struct nrc;
struct nrc_hif_device;
struct nrc_hif_ops;

/* Core device access */
extern struct nrc *nrc_hal_core_get_nw(void);
extern struct nrc_hif_device *nrc_hal_core_get_hdev(void);

/* HAL initialization */
extern int nrc_hal_core_nw_init(struct nrc *nw, struct nrc_hif_device *hdev);
extern void nrc_hal_core_nw_cleanup(struct nrc_hif_device *hdev,
				    struct nrc *nw);

/**
 * struct nrc_hal_ops - HAL operations for frontend modules
 *
 * @nw_start:           Start network device
 * @nw_stop:            Stop network device
 * @xmit_wlan_frame:    Transmit WLAN frame
 * @xmit_mcp_frame:     Transmit MCP frame
 * @xmit_injected_frame: Transmit injected frame (monitor mode)
 * @wim_alloc_skb:      Allocate SKB for WIM command
 * @wim_alloc_skb_vif:  Allocate SKB for WIM command with VIF
 * @wim_skb_add_tlv:    Add TLV to WIM SKB
 * @wim_send_sync:      Send WIM request, wait for the response (caller frees)
 * @wim_send_cmd_sync:  Same as @wim_send_sync for a request without payload
 * @wim_send:           Send WIM request without waiting for a response
 * @wim_send_cmd:       Same as @wim_send for a request without payload
 * @bd_get_tx_pwr:      Get TX power from board data
 * @tx_cleanup_queues:  Cleanup TX queues
 * @ps_request_sleep:   Request power save sleep
 * @ps_request_wake:    Request power save wake
 * @ps_request_tx_wake: Wake for frames queued in a TXQ (data waits for a TWT SP)
 * @ps_sleep_allowed:   A sleep request would be taken now (no hold, TWT SP timing)
 * @ps_hold_awake:      Wake the device and keep it awake (count) for a command
 * @ps_release_awake:   End a ps_hold_awake
 * @ps_twt_enable:      STA TWT PS allowed (one associated STA VIF only) or not
 * @tx_has_pending:     HAL holds frames/WIMs to send now (data held for a TWT SP excluded)
 * @tx_flush:           Wait until the WLAN queues hold nothing sendable now (MCP and TWT-held data not waited for)
 */
struct nrc_hal_ops {
	/* Network control */
	int (*nw_start)(void);
	int (*nw_stop)(void);

	/* Frame TX */
	int (*xmit_wlan_frame)(s8 vif_index, u16 aid, struct sk_buff *skb);
	int (*xmit_mcp_frame)(int subtype, struct sk_buff *skb,
			      bool hif_header_included);
	int (*xmit_injected_frame)(struct ieee80211_vif *vif,
				   struct ieee80211_sta *sta,
				   struct sk_buff *skb);

	/* WIM operations */
	struct sk_buff *(*wim_alloc_skb)(u16 cmd, int size);
	struct sk_buff *(*wim_alloc_skb_vif)(struct ieee80211_vif *vif, u16 cmd,
					     int size);
	void *(*wim_skb_add_tlv)(struct sk_buff *skb, u16 type, u16 len,
				 void *tlv);
	int (*wim_send_sync)(struct sk_buff *skb, int timeout,
			     bool use_mcp_path, struct sk_buff **skb_resp);
	int (*wim_send_cmd_sync)(u16 cmd, int timeout,
				 struct sk_buff **skb_resp);
	int (*wim_send)(struct sk_buff *skb, gfp_t gfp);
	int (*wim_send_cmd)(u16 cmd, gfp_t gfp);

	/* Board data */
	struct wim_bd_param *(*bd_get_tx_pwr)(u8 *cc);

	/* TX control */
	void (*tx_cleanup_queues)(void);

	/* Power save */
	int (*ps_request_sleep)(enum NRC_PS_MODE mode, u64 timeout,
				struct cfg80211_wowlan *wowlan,
				enum NRC_PS_REASON reason);
	int (*ps_request_wake)(int timeout_ms, enum NRC_PS_REASON reason);
	int (*ps_request_tx_wake)(bool mgmt);
	bool (*ps_sleep_allowed)(void);
	int (*ps_hold_awake)(int timeout_ms, enum NRC_PS_REASON reason);
	void (*ps_release_awake)(void);
	void (*ps_twt_enable)(bool enable);
	bool (*tx_has_pending)(void);
	int (*tx_flush)(int timeout_ms);
};

extern struct nrc_hal_ops *nrc_hal_core_get_ops(void);

/*
 * HAL Operations Inline Wrappers
 */

/* Network control */
static inline int nrc_hal_ops_nw_start(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->nw_start ? ops->nw_start() : -ENODEV;
}

static inline int nrc_hal_ops_nw_stop(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->nw_stop ? ops->nw_stop() : -ENODEV;
}

static inline void nrc_hal_ops_nw_restart(void)
{
	nrc_hal_ops_nw_stop();
	nrc_hal_ops_nw_start();
}

/* Frame TX */
static inline int nrc_hal_ops_xmit_wlan_frame(s8 vif_index, u16 aid,
					      struct sk_buff *skb)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->xmit_wlan_frame ?
		       ops->xmit_wlan_frame(vif_index, aid, skb) :
		       -ENODEV;
}

static inline int nrc_hal_ops_xmit_mcp_frame(int subtype, struct sk_buff *skb,
					     bool hif_header_included)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->xmit_mcp_frame ?
		       ops->xmit_mcp_frame(subtype, skb, hif_header_included) :
		       -ENODEV;
}

static inline int nrc_hal_ops_xmit_injected_frame(struct ieee80211_vif *vif,
						  struct ieee80211_sta *sta,
						  struct sk_buff *skb)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->xmit_injected_frame ?
		       ops->xmit_injected_frame(vif, sta, skb) :
		       -ENODEV;
}

/* WIM operations */
static inline struct sk_buff *nrc_hal_ops_wim_alloc_skb(u16 cmd, int size)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->wim_alloc_skb ? ops->wim_alloc_skb(cmd, size) : NULL;
}

static inline struct sk_buff *
nrc_hal_ops_wim_alloc_skb_vif(struct ieee80211_vif *vif, u16 cmd, int size)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->wim_alloc_skb_vif ?
		       ops->wim_alloc_skb_vif(vif, cmd, size) :
		       NULL;
}

static inline void *nrc_hal_ops_wim_skb_add_tlv(struct sk_buff *skb, u16 type,
						u16 len, void *tlv)
{
	struct nrc_hal_ops *ops;
	if (!skb)
		return NULL;
	ops = nrc_hal_core_get_ops();
	return ops && ops->wim_skb_add_tlv ?
		       ops->wim_skb_add_tlv(skb, type, len, tlv) :
		       NULL;
}

/* Caller must free response SKB with NRC_SKB_TRACK_WIM_FREE() */
static inline int nrc_hal_ops_wim_send_sync(struct sk_buff *skb, int timeout,
					    bool use_mcp_path,
					    struct sk_buff **skb_resp)
{
	struct nrc_hal_ops *ops;
	if (!skb)
		return -ENOMEM;
	ops = nrc_hal_core_get_ops();
	if (!ops || !ops->wim_send_sync) {
		/* Same ownership as nrc_wim_send_sync(): skb is consumed */
		dev_kfree_skb_any(skb);
		return -ENODEV;
	}
	return ops->wim_send_sync(skb, timeout, use_mcp_path, skb_resp);
}

/* Caller must free response SKB with NRC_SKB_TRACK_WIM_FREE() */
static inline int nrc_hal_ops_wim_send_cmd_sync(u16 cmd, int timeout,
						struct sk_buff **skb_resp)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->wim_send_cmd_sync ?
		       ops->wim_send_cmd_sync(cmd, timeout, skb_resp) :
		       -ENODEV;
}

/* @gfp: allocation context of the caller (GFP_ATOMIC when it cannot sleep) */
static inline int nrc_hal_ops_wim_send(struct sk_buff *skb, gfp_t gfp)
{
	struct nrc_hal_ops *ops;

	if (!skb)
		return -ENOMEM;
	ops = nrc_hal_core_get_ops();
	if (!ops || !ops->wim_send) {
		/* Same ownership as nrc_wim_send(): skb is consumed */
		dev_kfree_skb_any(skb);
		return -ENODEV;
	}
	return ops->wim_send(skb, gfp);
}

static inline int nrc_hal_ops_wim_send_cmd(u16 cmd, gfp_t gfp)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->wim_send_cmd ? ops->wim_send_cmd(cmd, gfp) : -ENODEV;
}

/* Board data */
static inline struct wim_bd_param *nrc_hal_ops_bd_get_tx_pwr(u8 *cc)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->bd_get_tx_pwr ? ops->bd_get_tx_pwr(cc) : NULL;
}

/* TX control */
static inline void nrc_hal_ops_tx_cleanup_queues(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	if (ops && ops->tx_cleanup_queues)
		ops->tx_cleanup_queues();
}

/* Power save */
static inline int nrc_hal_ops_ps_request_sleep(enum NRC_PS_MODE mode,
					       u64 timeout,
					       struct cfg80211_wowlan *wowlan,
					       enum NRC_PS_REASON reason)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->ps_request_sleep ?
		       ops->ps_request_sleep(mode, timeout, wowlan, reason) :
		       -ENODEV;
}

static inline int nrc_hal_ops_ps_request_wake(int timeout_ms,
					      enum NRC_PS_REASON reason)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();
	return ops && ops->ps_request_wake ?
		       ops->ps_request_wake(timeout_ms, reason) :
		       -ENODEV;
}

static inline int nrc_hal_ops_ps_request_tx_wake(bool mgmt)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->ps_request_tx_wake ? ops->ps_request_tx_wake(mgmt) :
						-ENODEV;
}

static inline bool nrc_hal_ops_ps_sleep_allowed(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->ps_sleep_allowed ? ops->ps_sleep_allowed() : false;
}

static inline int nrc_hal_ops_ps_hold_awake(int timeout_ms,
					    enum NRC_PS_REASON reason)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->ps_hold_awake ?
		       ops->ps_hold_awake(timeout_ms, reason) :
		       -ENODEV;
}

static inline void nrc_hal_ops_ps_release_awake(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	if (ops && ops->ps_release_awake)
		ops->ps_release_awake();
}

static inline void nrc_hal_ops_ps_twt_enable(bool enable)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	if (ops && ops->ps_twt_enable)
		ops->ps_twt_enable(enable);
}

static inline bool nrc_hal_ops_tx_has_pending(void)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->tx_has_pending ? ops->tx_has_pending() : false;
}

static inline int nrc_hal_ops_tx_flush(int timeout_ms)
{
	struct nrc_hal_ops *ops = nrc_hal_core_get_ops();

	return ops && ops->tx_flush ? ops->tx_flush(timeout_ms) : -ENODEV;
}

#endif /* _NRC_HAL_CORE_INTERFACE_H */
