// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"
#include "nrc-vendor.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-backend-hif-interface.h"

/* Local module headers */
#include "nrc-fw.h"
#include "wim.h"
#include "nrc-debug.h"
#include "nrc-bd.h"
#include "hif.h"
#include "nrc-tx.h"
#include "nrc-recovery.h"

static void nrc_wim_skb_bind_vif(struct sk_buff *skb, struct ieee80211_vif *vif)
{
	struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);

	txi->control.vif = vif;
}

struct sk_buff *nrc_wim_alloc_skb(u16 cmd, int size)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct sk_buff *skb;
	struct wim *wim;

	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return NULL;
	}

	if (cmd >= WIM_CMD_MAX) {
		ERR_WIM("Invalid WIM command: %d", cmd);
		return NULL;
	}

	/* Simple allocation - no tracking needed
	 * SKB lifecycle: alloc -> enqueue -> TX thread free
	 * Enqueue failure is caller's responsibility to handle */
	skb = dev_alloc_skb(size + sizeof(struct hif) + sizeof(struct wim));
	if (!skb) {
		ERR_WIM("Failed to allocate SKB for WIM cmd %d(%s), size=%d",
			cmd, nrc_wim_cmd_str(cmd),
			size + (int)sizeof(struct hif) +
			(int)sizeof(struct wim));
		return NULL;
	}

	/* Initialize SKB control block for driver-allocated SKBs */
	NRC_SKB_CB_INIT(skb);

	/* Track WIM SKB allocation - will be freed by TX thread */
	if (cmd == WIM_CMD_REQ_FW)
		NRC_SKB_TRACK_ALLOC(hdev, skb, HIF_TYPE_ND_WIM, false, false);
	else
		NRC_SKB_TRACK_ALLOC(hdev, skb, HIF_TYPE_WIM, false, false);

	/* Reserve room for HIF header (will be added during enqueue) */
	skb_reserve(skb, sizeof(struct hif));

	/* Put WIM header */
	wim = (struct wim *)skb_put(skb, sizeof(*wim));
	memset(wim, 0, sizeof(*wim));
	wim->cmd = cmd;
	wim->seqno = hdev->wim_seqno++;

	nrc_wim_skb_bind_vif(skb, NULL);

	return skb;
}

struct sk_buff *nrc_wim_alloc_skb_vif(struct ieee80211_vif *vif, u16 cmd,
				      int size)
{
	struct sk_buff *skb;

	skb = nrc_wim_alloc_skb(cmd, size);
	if (!skb)
		return NULL;

	nrc_wim_skb_bind_vif(skb, vif);

	return skb;
}

/**
 * wim_enqueue_to_tx - Enqueue WIM request to TX queue (internal use only)
 * @hdev: HIF device
 * @skb: WIM SKB (without HIF header)
 * @use_mcp_path: true for MCP queue, false for WLAN queue
 *
 * Prepends HIF header to WIM SKB and enqueues to appropriate TX queue.
 *
 * SKB ownership:
 * - On success: SKB ownership transferred to queue, freed by TX thread
 * - On failure: SKB freed immediately, caller notified with error
 *
 * WLAN path: Uses VIF index from mac80211, enqueues to hdev->queue[1]
 * MCP path: Uses VIF 0, enqueues to hdev->mcp_queue[1]
 *
 * Return: 0 on success, negative error code on failure
 */
static int wim_enqueue_to_tx(struct nrc_hif_device *hdev, struct sk_buff *skb,
			     bool use_mcp_path)
{
	struct hif *hif;
	struct wim *wim;
	u16 cmd = 0;
	int len = skb->len;
	int ret = 0;

	/* Extract WIM command for logging */
	if (len >= sizeof(struct wim)) {
		wim = (struct wim *)(skb->data);
		cmd = wim->cmd;
	}

	if (cmd >= WIM_CMD_MAX) {
		ERR_HIF("Invalid cmd %d", cmd);
		nrc_dump_wim(skb);
		/* Note: SKB doesn't have HIF header yet, so can't use nrc_hif_free_skb() */
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, false, false);
		return -EINVAL;
	}

	/* The firmware takes a HIF payload up to NRC_HIF_MAX_FRAME_LEN and
	 * rejects a longer one only after the host has spent slots on it;
	 * hif->len would also wrap past 64 KB. No request the driver builds
	 * comes near it, so this only stops one sized from outside. */
	if (len > NRC_HIF_MAX_FRAME_LEN) {
		ERR_HIF("WIM cmd %d(%s) too long for HIF TX (%d > %d bytes)",
			cmd, nrc_wim_cmd_str(cmd), len, NRC_HIF_MAX_FRAME_LEN);
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, false, false);
		return -EMSGSIZE;
	}

	/* Prepend HIF header */
	hif = (struct hif *)skb_push(skb, sizeof(struct hif));
	memset(hif, 0, sizeof(*hif));
	hif->type = HIF_TYPE_WIM;
	hif->subtype = HIF_WIM_SUB_REQUEST;
	hif->len = len;

	/* Validate HIF header after creation */
	VALIDATE_HIF_HEADER(skb, "nrc_xmit_wim_request");

	if (use_mcp_path) {
		/* MCP path: Always use VIF 0 */
		hif->vifindex = 0;
		hif->flags = HIF_HEADER_CALC_CHECKSUM(hif->type, hif->len);
		DBG_HIF("MCP WIM TX: subtype=%d, len=%d", HIF_WIM_SUB_REQUEST,
			len);
	} else {
		/* WLAN path: Get VIF index from mac80211 */
		struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);
		struct ieee80211_vif *vif = txi->control.vif;

		hif->vifindex = hw_vifindex(vif);

		/* WLAN path validation */
		if (hif->vifindex < 0 || hif->vifindex > NR_NRC_VIF - 1) {
			ERR_HIF("Invalid VIF Index %d, Ignore WIM cmd %d(%s)",
				hif->vifindex, cmd, nrc_wim_cmd_str(cmd));
			nrc_dump_wim(skb);
			/* SKB has HIF header now, use nrc_hif_free_skb() */
			nrc_hif_free_skb(hdev, skb);
			return -EINVAL;
		}
	}

	/* Check driver state - prevent WIM commands during shutdown/reboot/stopping */
	if (NRC_HIF_DRV_STATE(hdev) == NRC_DRV_REBOOT ||
	    NRC_HIF_DRV_STATE(hdev) == NRC_DRV_STOP) {
		ERR_HIF("%s: Driver in invalid state %s, ignore WIM cmd %d(%s)",
			use_mcp_path ? "MCP" : "WLAN", NRC_DRV_STATE_STR(hdev),
			cmd, nrc_wim_cmd_str(cmd));
		nrc_dump_wim(skb);
		/* SKB has HIF header now, use nrc_hif_free_skb() */
		nrc_hif_free_skb(hdev, skb);
		return -EBUSY;
	}

	/* No FW on the chip (see nrc_fw.loaded): nothing can answer */
	if (!READ_ONCE(hdev->fw.loaded)) {
		ERR_HIF("%s: no FW loaded, ignore WIM cmd %d(%s)",
			use_mcp_path ? "MCP" : "WLAN", cmd, nrc_wim_cmd_str(cmd));
		nrc_hif_free_skb(hdev, skb);
		return -ENODEV;
	}

	/* Enqueue SKB to appropriate queue based on path */
	if (use_mcp_path)
		ret = nrc_hif_enqueue_mcp_skb(hdev, skb);
	else
		ret = nrc_hif_enqueue_skb(hdev, skb);

	/* On enqueue failure, free SKB */
	if (ret < 0) {
		ERR_HIF("%s WIM enqueue failed: cmd=%d(%s), ret=%d, workqueue=%p",
			use_mcp_path ? "MCP" : "WLAN", cmd,
			nrc_wim_cmd_str(cmd), ret,
			use_mcp_path ? hdev->mcp_workqueue : hdev->workqueue);
		nrc_dump_wim(skb);
		/* SKB has HIF header, use nrc_hif_free_skb() */
		nrc_hif_free_skb(hdev, skb);
	}
	/* On success, SKB ownership transferred to queue */

	return ret;
}

static void wim_set_tlv(struct wim_tlv *tlv, u16 t, u16 l)
{
	tlv->t = t;
	tlv->l = l;
}

void *nrc_wim_skb_add_tlv(struct sk_buff *skb, u16 T, u16 L, void *V)
{
	struct wim_tlv *tlv;

	if (L == 0) {
		tlv = (struct wim_tlv *)(skb_put(skb, sizeof(struct wim_tlv)));
		wim_set_tlv(tlv, T, L);
		return (void *)skb->data;
	}

	tlv = (struct wim_tlv *)(skb_put(skb, tlv_len(L)));
	wim_set_tlv(tlv, T, L);

	if (V)
		memcpy(tlv->v, V, L);

	return (void *)tlv->v;
}

/*
 * WLAN-specific WIM functions (nrc_wim_change_sta, nrc_wim_hw_scan,
 * nrc_wim_install_key, nrc_wim_ampdu_action, etc.) have been moved to
 * frontend/nrc_wlan/nrc-wim-wlan.c as nrc_wim_wlan_* functions.
 * Core module only retains infrastructure functions (alloc, request, etc.)
 * and PS/credit management functions.
 */

/* Cipher type conversion - used by hif.c for TX encryption */
enum wim_cipher_type nrc_to_wim_cipher_type(u32 cipher)
{
	switch (cipher) {
	case WLAN_CIPHER_SUITE_WEP40:
		return WIM_CIPHER_TYPE_WEP40;
	case WLAN_CIPHER_SUITE_WEP104:
		return WIM_CIPHER_TYPE_WEP104;
	case WLAN_CIPHER_SUITE_TKIP:
		return WIM_CIPHER_TYPE_TKIP;
	case WLAN_CIPHER_SUITE_CCMP:
		return WIM_CIPHER_TYPE_CCMP;
	case WLAN_CIPHER_SUITE_AES_CMAC:
	case WLAN_CIPHER_SUITE_BIP_GMAC_128:
	case WLAN_CIPHER_SUITE_BIP_GMAC_256:
		return WIM_CIPHER_TYPE_NONE;
	default:
		return WIM_CIPHER_TYPE_INVALID;
	}
}

/* HIF reset functions - used by SPI callback for error recovery */
bool nrc_wim_reset_hif_tx(struct nrc_hif_device *hdev)
{
	struct sk_buff *resp_skb = NULL;
	struct wim *wim;
	int ret;

	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return false;
	}

	ret = nrc_wim_send_cmd_sync(WIM_CMD_RESET_HIF_TX, WIM_RESP_TIMEOUT,
				    &resp_skb);

	if (resp_skb) {
		wim = (struct wim *)resp_skb->data;
		NRC_SKB_TRACK_WIM_FREE(hdev, resp_skb, wim->cmd, wim->event,
				       true, false);
	}

	return (ret == 0);
}

/**
 * nrc_wim_cleanup_pending_responses - Clean up all pending WIM responses
 * @hdev: HIF device
 *
 * Frees response SKBs left over after a firmware reset and releases waiting
 * requests without a response.
 *
 * Called when the FW is reset or lost (WDT expired, FW lost, FW ready) and
 * from nrc_wim_response_deinit().
 */
void nrc_wim_cleanup_pending_responses(struct nrc_hif_device *hdev)
{
	struct wim_response *r;
	struct sk_buff *orphan;
	int i;

	if (!hdev || !hdev->wim_resp)
		return;

	for (i = 0; i < WIM_CMD_MAX; i++) {
		r = &hdev->wim_resp[i];
		spin_lock(&r->lock);
		orphan = r->skb;
		r->skb = NULL;
		/* Release the waiter without a response */
		if (r->waiting) {
			r->waiting = false;
			complete(&r->work);
		}
		spin_unlock(&r->lock);
		if (orphan) {
			DBG_WIM("Cleaning up pending WIM response for cmd %d(%s)",
				i, nrc_wim_cmd_str(i));
			NRC_SKB_TRACK_WIM_FREE(hdev, orphan, i, 0, true, false);
		}
	}
}

void nrc_wim_handle_fw_ready(struct nrc_hif_device *hdev)
{
	struct regulatory_request request;
	struct nrc_hal_event_data hal_event = {
		.frontend_type = NRC_FRONTEND_WLAN,
		.type = NRC_HAL_EVT_REG_NOTIFIER,
		.data = &request,
		.data_len = sizeof(request),
	};

	/* Clean up all pending WIM responses from before FW reset */
	nrc_wim_cleanup_pending_responses(hdev);

	nrc_hif_ops_rx_thread_resume();

	nrc_hal_trigger_event(&hal_event);
}

#define MAC_ADDR_LEN 6
void nrc_wim_handle_fw_reload(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR_WIM("Invalid HIF device or ops");
		return;
	}

	DBG_PS("[%s,L%d] WDT recovery: Reloading firmware", __func__, __LINE__);

	/* Cleanup TX queues before FW reload */
	nrc_tx_cleanup_queues();

	/* nrc_fw_reload handles FW loading for PS wake scenarios */
	if (nrc_fw_reload(hdev) != 0) {
		ERR_WIM("Failed to reload firmware from host");
	}
}

int nrc_wim_response_init(struct nrc_hif_device *hdev)
{
	int i;

	if (hdev->wim_resp) {
		ERR_WIM("WIM response already exists, cleaning up first");
		nrc_wim_response_deinit(hdev);
	}

	hdev->wim_resp =
		kcalloc(WIM_CMD_MAX, sizeof(struct wim_response), GFP_KERNEL);
	if (!hdev->wim_resp) {
		ERR_WIM("Failed to allocate memory for WIM response");
		return -ENOMEM;
	}

	for (i = 0; i < WIM_CMD_MAX; i++) {
		mutex_init(&hdev->wim_resp[i].waiter);
		spin_lock_init(&hdev->wim_resp[i].lock);
		init_completion(&hdev->wim_resp[i].work);
	}

	return 0;
}

int nrc_wim_response_deinit(struct nrc_hif_device *hdev)
{
	if (!hdev) {
		ERR_WIM("Invalid HIF device or ops");
		return -EINVAL;
	}

	if (hdev->wim_resp) {
		/* Unblock waiters and free stored responses */
		nrc_wim_cleanup_pending_responses(hdev);
		kfree(hdev->wim_resp);
		hdev->wim_resp = NULL;
	}

	return 0;
}

int nrc_wim_response_handler(struct sk_buff *skb)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct wim_response *r;
	struct wim *wim;
	bool stored;

	if (!hdev || !skb) {
		ERR_WIM("Invalid parameters for WIM response handler");
		return -EINVAL;
	}

	wim = (struct wim *)skb->data;

	DBG_WIM("Processing response cmd %d(%s)", wim->cmd,
		nrc_wim_cmd_str(wim->cmd));

	/* Validate WIM command range */
	if (wim->cmd >= WIM_CMD_MAX) {
		ERR_WIM("Invalid WIM command %d >= %d", wim->cmd, WIM_CMD_MAX);
		return -EINVAL;
	}

	r = &hdev->wim_resp[wim->cmd];
	spin_lock(&r->lock);
	/* The first response goes to the waiting request, which takes it */
	stored = r->waiting;
	if (stored) {
		r->waiting = false;
		r->skb = skb;
		complete(&r->work);
	}
	spin_unlock(&r->lock);

	if (!stored) {
		/* No request waits: sent with nrc_wim_send(), timed out, or a
		 * duplicate response. The caller frees the SKB.
		 */
		DBG_WIM("[RX] No completion waiter for wim[%d] (%s), SKB will be freed by caller",
			wim->cmd, nrc_wim_cmd_str(wim->cmd));
		return 0;
	}
	return 1; /* SKB stored, caller should NOT free */
}

int nrc_wim_update_tx_credit(struct nrc_hif_device *hdev, struct wim *wim,
			     unsigned int len)
{
	struct wim_credit_report *r = (void *)(wim + 1);
	int ac;
	bool changed = false;
	bool credit_increased = false;
	static int prev_credit[IEEE80211_NUM_ACS * 3] = {0};
	int credit[IEEE80211_NUM_ACS * 3];
	/* Trigger TX queue kick event to WLAN layer */
	struct nrc_hal_event_data event = {
		.type = NRC_HAL_EVT_KICK_TXQ,
	};

	/* The report body is read in full below; a short event is dropped */
	if (len < sizeof(struct wim) + sizeof(struct wim_credit_report)) {
		NRC_HAL_DROP_INC(credit_short);
		pr_err_ratelimited("nrc: drop short credit report (len=%u)\n",
				   len);
		return -EINVAL;
	}

	/*
	 * Bound each value by the queue's limit; a queue that
	 * nrc_init_credit_queue gave no limit gets no credit from firmware.
	 */
	for (ac = 0; ac < (IEEE80211_NUM_ACS * 3); ac++)
		credit[ac] = min_t(int, r->v.ac[ac],
				   hdev->credit.credit_max[ac]);

	/* Check if any credit value has changed or increased */
	for (ac = 0; ac < (IEEE80211_NUM_ACS * 3); ac++) {
		if (prev_credit[ac] != credit[ac]) {
			changed = true;
			/* Credit increased means FW processed TX, so host can send more */
			if (credit[ac] > prev_credit[ac])
				credit_increased = true;
		}
	}

	/* Update credits */
	for (ac = 0; ac < (IEEE80211_NUM_ACS * 3); ac++) {
		atomic_set(&hdev->credit.tx_credit[ac], credit[ac]);
		prev_credit[ac] = credit[ac];
	}

	/* Log only when credit values actually change */
	if (changed) {
		DBG_CREDIT(
			"ac[0-3]=%d,%d,%d,%d ac[4-7]=%d,%d,%d,%d ac[8-11]=%d,%d,%d,%d%s",
			(int)atomic_read(&hdev->credit.tx_credit[0]),
			(int)atomic_read(&hdev->credit.tx_credit[1]),
			(int)atomic_read(&hdev->credit.tx_credit[2]),
			(int)atomic_read(&hdev->credit.tx_credit[3]),
			(int)atomic_read(&hdev->credit.tx_credit[4]),
			(int)atomic_read(&hdev->credit.tx_credit[5]),
			(int)atomic_read(&hdev->credit.tx_credit[6]),
			(int)atomic_read(&hdev->credit.tx_credit[7]),
			(int)atomic_read(&hdev->credit.tx_credit[8]),
			(int)atomic_read(&hdev->credit.tx_credit[9]),
			(int)atomic_read(&hdev->credit.tx_credit[10]),
			(int)atomic_read(&hdev->credit.tx_credit[11]),
			credit_increased ? " [+]" : "");
	}

	/* Trigger TXQ kick only when credit increased (FW ready for more TX) */
	if (credit_increased)
		nrc_hal_trigger_event(&event);

	return 0;
}

int nrc_wim_set_ps(struct nrc_hif_device *hdev, enum NRC_PS_MODE mode,
		   u64 timeout, struct cfg80211_wowlan *wowlan)
{
	struct sk_buff *skb;
	struct wim_pm_param *p;
	int i;

	skb = nrc_wim_alloc_skb(WIM_CMD_SET,
				tlv_len(sizeof(struct wim_pm_param)));
	if (!skb) {
		ERR_WIM("Failed to allocate SKB for WIM_CMD_SET PS");
		return -ENOMEM;
	}

	p = nrc_wim_skb_add_tlv(skb, WIM_TLV_PS_ENABLE,
				sizeof(struct wim_pm_param), NULL);
	*(struct wim_pm_param *)p = (struct wim_pm_param){0};

	p->ps_mode = mode;
	p->ps_enable = 1;
	p->ps_timeout = 0; /* deprecated modem sleep config */
	p->ps_wakeup_pin = NRC_PARAM_POWER_SAVE_GPIO(hdev, 1);
	p->ps_wakeup_high = NRC_PARAM_POWER_SAVE_GPIO(hdev, 2);
	p->ps_duration = timeout;

	VBS_PS("WIM PS: %d(%s) en=%d dur=%llu pin=%d ah=%d", p->ps_mode,
	       nrc_ps_mode_str(mode), p->ps_enable, p->ps_duration,
	       p->ps_wakeup_pin, p->ps_wakeup_high);

	if (wowlan) {
		p->wowlan_wakeup_host_pin = TARGET_GPIO_FOR_WAKEUP_HOST;
		p->wowlan_enable_any = wowlan->any;
		p->wowlan_enable_magicpacket = wowlan->magic_pkt;
		p->wowlan_enable_disconnect = wowlan->disconnect;
		p->wowlan_n_patterns = wowlan->n_patterns;
		for (i = 0; i < wowlan->n_patterns; i++) {
			p->wp[i].offset = (u8)wowlan->patterns[i].pkt_offset;
			p->wp[i].pattern_len =
				(u8)wowlan->patterns[i].pattern_len;
			p->wp[i].mask_len =
				DIV_ROUND_UP(p->wp[i].pattern_len, 8);
			memcpy(p->wp[i].pattern, wowlan->patterns[i].pattern,
			       p->wp[i].pattern_len);
			memcpy(p->wp[i].mask, wowlan->patterns[i].mask,
			       p->wp[i].mask_len);
		}
	}

	return nrc_wim_send(skb, GFP_KERNEL);
}

/* 0, or -EINVAL when a request of @cmd cannot be sent */
static int wim_req_check(struct nrc_hif_device *hdev, u16 cmd)
{
	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return -EINVAL;
	}
	if (cmd >= WIM_CMD_MAX) {
		ERR_WIM("invalid WIM command %d", cmd);
		return -EINVAL;
	}
	if (!hdev->wim_resp) {
		ERR_WIM("wim response is null");
		return -EINVAL;
	}
	return 0;
}

/*
 * Queue a clone of the request to the TX thread, which frees the clone after
 * sending it. The caller keeps and frees @skb.
 */
static int wim_xmit(struct nrc_hif_device *hdev, struct sk_buff *skb, u16 cmd,
		    bool use_mcp_path, gfp_t gfp)
{
	struct sk_buff *skb_tx = skb_clone(skb, gfp);

	if (!skb_tx) {
		ERR_WIM("Failed to clone SKB for cmd %d(%s)", cmd,
			nrc_wim_cmd_str(cmd));
		return -ENOMEM;
	}
	NRC_SKB_TRACK_ALLOC(hdev, skb_tx, HIF_TYPE_WIM, false, false);

	/* wim_enqueue_to_tx() frees skb_tx on failure */
	return wim_enqueue_to_tx(hdev, skb_tx, use_mcp_path) ? -EIO : 0;
}

/* End the wait on @r and take its response; NULL when none arrived */
static struct sk_buff *wim_resp_take(struct wim_response *r)
{
	struct sk_buff *resp;

	spin_lock(&r->lock);
	resp = r->skb;
	r->skb = NULL;
	r->waiting = false;
	spin_unlock(&r->lock);
	return resp;
}

/**
 * nrc_wim_send - Send a WIM request without waiting for a response
 * @skb: request from nrc_wim_alloc_skb(); consumed on every path
 * @gfp: allocation context of the caller (GFP_ATOMIC when it cannot sleep)
 *
 * Return: 0 when queued for TX, -EINVAL, -ENOMEM or -EIO otherwise.
 */
int nrc_wim_send(struct sk_buff *skb, gfp_t gfp)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	u16 cmd;
	int ret;

	if (!skb) {
		ERR_WIM("NULL request SKB");
		return -EINVAL;
	}
	cmd = ((struct wim *)skb->data)->cmd;

	ret = wim_req_check(hdev, cmd);
	if (!ret) {
		DBG_WIM("send: cmd=%d(%s)", cmd, nrc_wim_cmd_str(cmd));
		ret = wim_xmit(hdev, skb, cmd, false, gfp);
	}

	NRC_SKB_TRACK_WIM_FREE(hdev, skb, cmd, 0, false, false);
	return ret;
}

/**
 * nrc_wim_send_sync - Send a WIM request and wait for its response
 * @skb: request from nrc_wim_alloc_skb(); consumed on every path
 * @timeout: response timeout in jiffies
 * @use_mcp_path: true to use the MCP TX path, false for the WLAN TX path
 * @skb_resp: the response on success; the caller frees it with
 *            NRC_SKB_TRACK_WIM_FREE()
 *
 * Sleeps until the response arrives or @timeout. The response carries no
 * request id, so requests of one command are serialized from send to response.
 * That keeps concurrent requests of one command apart, but not a request from
 * a late reply: a reply that arrives after its request timed out is taken by
 * the next request of the same command, whose own reply is then dropped.
 *
 * Return: 0 on success, -EINVAL (bad request, no or bad response), -ENOMEM,
 *         -EIO (TX enqueue failed) or -ETIMEDOUT.
 */
int nrc_wim_send_sync(struct sk_buff *skb, int timeout, bool use_mcp_path,
		      struct sk_buff **skb_resp)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct sk_buff *resp = NULL;
	struct wim_response *r;
	unsigned long left = 0;
	u16 cmd;
	int ret;

	might_sleep();

	if (!skb || !skb_resp) {
		ERR_WIM("NULL request SKB or response pointer");
		if (skb)
			NRC_SKB_TRACK_WIM_FREE(hdev, skb, 0, 0, false, false);
		return -EINVAL;
	}
	*skb_resp = NULL;
	cmd = ((struct wim *)skb->data)->cmd;

	ret = wim_req_check(hdev, cmd);
	if (ret)
		goto out;

	DBG_WIM("request: cmd=%d(%s) timeout_ms=%u path=%s", cmd,
		nrc_wim_cmd_str(cmd), jiffies_to_msecs(timeout),
		use_mcp_path ? "MCP" : "WLAN");

	r = &hdev->wim_resp[cmd];
	mutex_lock(&r->waiter);
	spin_lock(&r->lock);
	reinit_completion(&r->work);
	r->waiting = true;
	spin_unlock(&r->lock);

	ret = wim_xmit(hdev, skb, cmd, use_mcp_path, GFP_KERNEL);
	if (!ret) {
		/* nrc_ps_dynamic_work() does not request sleep while this is non-zero */
		atomic_inc(&hdev->wim_waiting);
		left = wait_for_completion_timeout(&r->work, timeout);
		atomic_dec(&hdev->wim_waiting);
	}
	resp = wim_resp_take(r);
	mutex_unlock(&r->waiter);
	if (ret)
		goto out;

	if (!resp) {
		ret = -EINVAL;
		if (!left) {
			ERR_WIM("Timeout cmd %d(%s)", cmd, nrc_wim_cmd_str(cmd));
			nrc_hif_dump_slot_credit("WIM_TIMEOUT");
			ret = -ETIMEDOUT;
			/*
			 * Communication error: let the backend check the chip,
			 * so later requests fail at once if the FW is gone
			 * (see nrc_fw.loaded).
			 */
			nrc_hif_ops_check_fw_lost();
			if (READ_ONCE(hdev->fw.loaded))
				nrc_recovery_inc(hdev, NRC_RECOVERY_WIM_ERR);
		} else if (!READ_ONCE(hdev->fw.loaded)) {
			/* Waiters are released without a response when the FW is lost */
			ERR_WIM("No response for cmd %d(%s): no FW loaded", cmd,
				nrc_wim_cmd_str(cmd));
		} else {
			ERR_WIM("WIM response SKB is NULL for cmd %d(%s)", cmd,
				nrc_wim_cmd_str(cmd));
		}
		goto out;
	}

	if (resp->len < sizeof(struct wim)) {
		ERR_WIM("Request: Invalid SKB data for cmd %d(%s)", cmd,
			nrc_wim_cmd_str(cmd));
		ret = -EINVAL;
		goto out;
	}

	NRC_SKB_TRACK_WIM_FREE(hdev, skb, cmd, 0, false, false);
	*skb_resp = resp;
	nrc_recovery_zero(hdev, NRC_RECOVERY_WIM_ERR);
	return 0;

out:
	if (resp)
		NRC_SKB_TRACK_WIM_FREE(hdev, resp, cmd, 0, true, false);
	NRC_SKB_TRACK_WIM_FREE(hdev, skb, cmd, 0, false, false);
	return ret;
}

/**
 * nrc_wim_send_cmd_sync - nrc_wim_send_sync() for a request without payload
 * @cmd: WIM command
 * @timeout: response timeout in jiffies
 * @skb_resp: the response on success (see nrc_wim_send_sync())
 *
 * Return: same as nrc_wim_send_sync().
 */
int nrc_wim_send_cmd_sync(u16 cmd, int timeout, struct sk_buff **skb_resp)
{
	struct sk_buff *skb;

	*skb_resp = NULL;
	skb = nrc_wim_alloc_skb(cmd, 0);
	if (!skb)
		return -ENOMEM;

	return nrc_wim_send_sync(skb, timeout, false, skb_resp);
}

/**
 * nrc_wim_send_cmd - nrc_wim_send() for a request without payload
 * @cmd: WIM command
 * @gfp: allocation context of the caller
 *
 * Return: same as nrc_wim_send().
 */
int nrc_wim_send_cmd(u16 cmd, gfp_t gfp)
{
	struct sk_buff *skb = nrc_wim_alloc_skb(cmd, 0);

	if (!skb)
		return -ENOMEM;

	return nrc_wim_send(skb, gfp);
}
