// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/gpio.h>
#include <linux/ip.h>
#include <linux/tcp.h>

/* Linux networking headers */
#include <net/mac80211.h>

/* Common directory headers - Core */
#include "nrc-build-config.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-trx-stats.h"

/* Local module headers */
#include "hif.h"
#include "wim.h"
#include "nrc-vendor.h"
#include "nrc-tx.h"
#include "nrc-init.h"
#include "nrc-bd.h"
#include "nrc-debug.h"
#include "nrc-ps.h"
#include "nrc-debug-common.h"

struct nrc_hif_device *nrc_hif_alloc(struct device *dev, void *priv,
				     struct nrc_hif_ops *ops)
{
	struct nrc_hif_device *hdev;
	int i;

	hdev = kzalloc(sizeof(*hdev), GFP_KERNEL);
	if (!hdev) {
		return NULL;
	}

	/* Initialize WLAN frontend wim and frame queue */
	for (i = 0; i < ARRAY_SIZE(hdev->queue); i++) {
		skb_queue_head_init(&hdev->queue[i]);
	}
	atomic_set(&hdev->queue_pending, 0);

	/* Initialize MCP frontend wim and frame queue */
	for (i = 0; i < ARRAY_SIZE(hdev->mcp_queue); i++) {
		skb_queue_head_init(&hdev->mcp_queue[i]);
	}
	atomic_set(&hdev->mcp_queue_pending, 0);
	atomic_set(&hdev->mcp_active, 0);

	atomic_set(&hdev->drv_state, NRC_DRV_INIT);
	atomic_set(&hdev->frontend_count, 0);

	/* Initialize WLAN frontend work */
	INIT_WORK(&hdev->work, nrc_hif_wlan_work);
	/* Initialize MCP frontend work */
	INIT_WORK(&hdev->mcp_work, nrc_hif_mcp_work);

	init_completion(&hdev->wake_done);
	init_completion(&hdev->keep_alive);

	hdev->hif_ops = ops;
	hdev->priv = priv;
	hdev->dev = dev;

	/* Allocate shared parameters structure */
	hdev->params = nrc_params_alloc();
	if (!hdev->params) {
		ERR_HIF("Failed to allocate parameters structure");
		kfree(hdev);
		return NULL;
	}

	/* Initialize WIM response system */
	if (nrc_wim_response_init(hdev) < 0) {
		ERR_HIF("Failed to initialize WIM response system");
		nrc_params_free(hdev->params);
		kfree(hdev);
		return NULL;
	}

	/* Allocate shared debug structure */
	hdev->debug = nrc_debug_alloc();
	if (!hdev->debug) {
		ERR_HIF("Failed to allocate debug structure");
		nrc_params_free(hdev->params);
		kfree(hdev);
		return NULL;
	}

	/* Initialize power save structure */
	nrc_ps_lock_init(&hdev->ps);
	init_waitqueue_head(&hdev->ps.state_wq);
	nrc_ps_twt_init(hdev);
	hdev->ps.mode = NRC_PS_NONE;
	nrc_ps_write_state(&hdev->ps, NRC_PS_STATE_WAKE);
	hdev->ps.modem_enabled = false;
	hdev->ps.timeout = 0;
	hdev->ps.last_sleep_timeout_ms = 0;

	return hdev;
}

void nrc_hif_free(struct nrc_hif_device *hdev)
{
	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return;
	}

	DBG_HIF("free()");

	nrc_hal_stop(hdev);
	/* hdev goes away below; the watchdog looks it up when it fires */
	nrc_ps_wake_wd_cancel_sync();
	/* The backend outlives this hdev: detach it before any member goes */
	nrc_backend_clear_hal_core_refs(hdev);

	/* Cleanup WIM response system */
	nrc_wim_response_deinit(hdev);

	/* Free shared parameters structure */
	if (hdev->params) {
		nrc_params_free(hdev->params);
		hdev->params = NULL;
	}

	/* Free shared debug structure */
	if (hdev->debug) {
		nrc_debug_free(hdev->debug);
		hdev->debug = NULL;
	}

	nrc_bd_free(hdev);

	kfree(hdev);
}

/**
 * nrc_hif_reset_slot_credit - Reset HIF slot and credit counters
 *
 * Initializes slot head/tail pointers and credit queues to zero.
 * Called during FW download, PS wake, and WDT recovery.
 */
void nrc_hif_reset_slot_credit(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	int ac;

	if (!hdev) {
		ERR_HIF("No HIF device for reset_slot_credit");
		return;
	}

	DBG_HIF("[%s] ps_state=%s", __func__, NRC_PS_STATE_STR(hdev));

	/* Reset slot head/tail pointers */
	hdev->slot[RX_SLOT].tail = hdev->slot[RX_SLOT].head = 0;
	hdev->slot[TX_SLOT].tail = hdev->slot[TX_SLOT].head = 0;

	/* Reset credit queues */
	{
		unsigned long flags;
		CREDIT_LOCK(hdev, flags);
		for (ac = 0; ac < CREDIT_QUEUE_MAX; ac++) {
			hdev->credit.front[ac] = 0;
			hdev->credit.rear[ac] = 0;
		}
		CREDIT_UNLOCK(hdev, flags);
	}
}

/**
 * nrc_hif_dump_slot_credit - Dump slot and credit state to kernel log
 * @tag: Caller context string for identifying the log source
 *
 * Prints TX/RX slot head/tail/count and per-AC credit front/rear/max.
 * Call from error paths (WIM timeout, xmit timeout) to aid diagnosis.
 */
void nrc_hif_dump_slot_credit(const char *tag)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	unsigned long flags;
	int i;

	if (!hdev) {
		ERR_HIF("[%s] dump failed: no hdev", tag);
		return;
	}

	ERR_HIF("[%s] SLOT TX(h=%u t=%u avail=%u cnt=%u) "
		"RX(h=%u t=%u avail=%u cnt=%u) ps=%s drv=%s",
		tag, hdev->slot[TX_SLOT].head, hdev->slot[TX_SLOT].tail,
		(u16)(hdev->slot[TX_SLOT].head - hdev->slot[TX_SLOT].tail),
		hdev->slot[TX_SLOT].count, hdev->slot[RX_SLOT].head,
		hdev->slot[RX_SLOT].tail,
		(u16)(hdev->slot[RX_SLOT].head - hdev->slot[RX_SLOT].tail),
		hdev->slot[RX_SLOT].count, NRC_PS_STATE_STR(hdev),
		NRC_DRV_STATE_STR(hdev));

	CREDIT_LOCK(hdev, flags);
	for (i = 0; i < CREDIT_QUEUE_MAX; i++) {
		if (hdev->credit.credit_max[i] > 0) {
			ERR_HIF("[%s] CREDIT[%d] front=%u rear=%u max=%u", tag,
				i, hdev->credit.front[i], hdev->credit.rear[i],
				hdev->credit.credit_max[i]);
		}
	}
	CREDIT_UNLOCK(hdev, flags);
}

void nrc_hif_free_skb(struct nrc_hif_device *hdev, struct sk_buff *skb)
{
	struct hif *hif = NULL;
	struct frame_hdr *fh = NULL;
	int credit;
	struct nrc_hal_event_data event = {
		.type = NRC_HAL_EVT_FREE_SKB, .data = NULL, .data_len = 0};

	if (WARN_ON_ONCE(!skb)) {
		ERR_HIF("skb is NULL!");
		return;
	}
	hif = (void *)skb->data;
	fh = (struct frame_hdr *)(hif + 1);

	/* Validate HIF type */
	if (hif->type >= HIF_TYPE_MAX) {
		ERR_HIF("Invalid HIF type %d (>= HIF_TYPE_MAX=%d), freeing SKB anyway",
			hif->type, HIF_TYPE_MAX);
		/* Use HIF_TYPE_WIM as fallback for invalid types */
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, false, false);
		return;
	}

	if (hif->type == HIF_TYPE_FRAME) {
		u8 ac;

		/* Check if this is an MCP frame (no frame_hdr structure) */
		if (hif->subtype == HIF_FRAME_SUB_MCP_PROTOCOL ||
		    hif->subtype == HIF_FRAME_SUB_MCP_DATA) {
			/* MCP frames: HIF header only, no frame_hdr, no credit accounting */
			DBG_HIF("MCP frame free: subtype=%d, len=%u",
				hif->subtype, skb->len);
			NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, false,
					   false);
			return;
		}

		/* WLAN frames: HIF + frame_hdr, requires credit accounting */
		ac = fh->flags.tx.ac;

		/* Validate AC index to prevent array overflow */
		if (ac >= (IEEE80211_NUM_ACS * 3)) {
			ERR_HIF("Invalid AC %d (>= %d) in FRAME, possible corruption",
				ac, IEEE80211_NUM_ACS * 3);
			/* Free SKB without credit accounting */
			NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, false,
					   false);
			return;
		}

		credit = DIV_ROUND_UP(skb->len, hdev->fw.info.buffer_size);
		DBG_TX("%s ac:%d, pend:%d, credit:%d", __func__, ac,
		       atomic_read(&hdev->credit.tx_pend[ac]), credit);
		atomic_sub(credit, &hdev->credit.tx_pend[ac]);

		/* Track FRAME SKB free after SPI TX complete (indirect alloc from mac80211) */
		/* Note: mac80211 will free this SKB, so count only without freeing */
		NRC_SKB_TRACK_FREE(hdev, NULL, HIF_TYPE_FRAME, false, true);

		event.data = skb;
		event.data_len = skb->len;
		nrc_hal_trigger_event(&event);

		return;
	}

	/* Other types not created by mac80211 (WIM, LOG, etc.) */
	/* Track all HIF types uniformly */
	NRC_SKB_TRACK_FREE(hdev, skb, hif->type, false, false);
}

/*******************************************************************************
* FunctionName : is_mgmt
* Description : Check if the skb is a management frame
* Parameters : skb(socket buffer)
* Returns : T/F (bool) T:management frame, F:not management frame
*******************************************************************************/
static bool is_mgmt(struct sk_buff *skb)
{
	struct hif *hif;
	struct ieee80211_hdr *mhdr;

	u8 *p;
	p = (u8 *)skb->data;
	hif = (void *)p;

	if (hif->type != HIF_TYPE_FRAME)
		return false;

	/* MCP frames don't have frame_hdr, so they can't be mgmt frames */
	if (hif->subtype == HIF_FRAME_SUB_MCP_PROTOCOL ||
	    hif->subtype == HIF_FRAME_SUB_MCP_DATA)
		return false;

	mhdr = (void *)(p + sizeof(struct hif) + sizeof(struct frame_hdr));

	if (ieee80211_is_mgmt(mhdr->frame_control))
		return true;

	return false;
}

/*******************************************************************************
* FunctionName : is_urgent_frame
* Description : Check if the frame is urgent
* Parameters : skb(socket buffer)
* Returns : T/F (bool)
*******************************************************************************/
static bool is_urgent_frame(struct sk_buff *skb)
{
	bool ret = false;
	if (is_mgmt(skb))
		ret = true;
	/*
	 * add other conditions for checking urgent frame.
	 * else if (is_tcp_ack(skb)) {...}
	 */
	return ret;
}

/*******************************************************************************
* FunctionName : enqueue_urgent
* Description : Put an urgent frame ahead of the other frames of a queue, but
*		behind the urgent frames already there: they go out in the
*		order they came, which a receiver wants of the PNs the host
*		gave them. A deauth still goes to the head, where
*		nrc_hif_dequeue_wlan_skb() looks for it to send it before a
*		WIM removes its key [CB#12004].
* Parameters : q(queue), skb(socket buffer)
* Returns : None
*******************************************************************************/
static void enqueue_urgent(struct sk_buff_head *q, struct sk_buff *skb)
{
	struct ieee80211_hdr *mh = (void *)(skb->data + sizeof(struct hif) +
					    sizeof(struct frame_hdr));
	struct sk_buff *p, *prev = NULL;
	unsigned long flags;

	spin_lock_irqsave(&q->lock, flags);
	if (!ieee80211_is_deauth(mh->frame_control)) {
		skb_queue_walk(q, p) {
			if (!is_urgent_frame(p))
				break;
			prev = p;
		}
	}
	if (prev)
		__skb_queue_after(q, prev, skb);
	else
		__skb_queue_head(q, skb);
	spin_unlock_irqrestore(&q->lock, flags);
}

int nrc_hif_enqueue_skb(struct nrc_hif_device *hdev, struct sk_buff *skb)
{
	struct hif *hif = (void *)skb->data;
	struct sk_buff_head *q;

	if ((hif == NULL) || (hdev == NULL)) {
		ERR_HIF("enqueue_skb failed: null pointer (hif=%p, hdev=%p)",
			hif, hdev);
		return -EINVAL;
	}

	/* Validate HIF header before enqueuing */
	VALIDATE_HIF_HEADER(skb, "nrc_hif_enqueue_skb");
	nrc_trx_stats_hif_tx();

	if (hif->type != HIF_TYPE_FRAME && hif->type != HIF_TYPE_WIM &&
	    hif->type != HIF_TYPE_LOOPBACK) {
		ERR_HIF("enqueue_skb failed: invalid HIF type (%d)", hif->type);
		WARN_ON_ONCE(true);
		return -EINVAL;
	}

	/* Check workqueue before enqueuing to prevent orphaned SKBs */
	if (hdev->workqueue == NULL) {
		ERR_HIF("enqueue_skb failed: workqueue is null");
		return -EINVAL;
	}

	/* Map HIF type to queue index:
	 * queue[0] = FRAME packets
	 * queue[1] = WIM commands (and LOOPBACK)
	 */
	q = &hdev->queue[hif->type == HIF_TYPE_FRAME ? 0 : 1];
	/* Urgent frames (management) go first, so a busy data queue cannot
	 * hold up a connection.
	 */
	if (!NRC_DRV_IS_RUNNING(hdev) || !is_urgent_frame(skb))
		skb_queue_tail(q, skb);
	else if (hif->type == HIF_TYPE_FRAME)
		enqueue_urgent(q, skb);
	else
		skb_queue_head(q, skb);

	NRC_SKB_TRACK_QUEUE(hdev, skb, hif->type, false);

	/* Schedule work handler */
	if (atomic_cmpxchg(&hdev->queue_pending, 0, 1) == 0) {
		queue_work(hdev->workqueue, &hdev->work);
	}

	return 0;
}

/**
 * nrc_hif_enqueue_mcp_skb - Enqueue SKB to MCP queue
 * @hdev: HIF device
 * @skb: Socket buffer to enqueue
 *
 * Enqueues frame to MCP-specific queue and schedules MCP work handler.
 * MCP uses separate queues from WLAN to avoid interference.
 *
 * Return: 0 on success, -EINVAL or -ENOBUFS on failure.
 */
int nrc_hif_enqueue_mcp_skb(struct nrc_hif_device *hdev, struct sk_buff *skb)
{
	struct hif *hif = (void *)skb->data;

	if ((hif == NULL) || (hdev == NULL)) {
		ERR_HIF("MCP enqueue_skb failed: null pointer (hif=%p, hdev=%p)",
			hif, hdev);
		return -EINVAL;
	}

	/* Validate HIF header before enqueuing to MCP queue */
	VALIDATE_HIF_HEADER(skb, "nrc_hif_enqueue_mcp_skb");

	if (hif->type != HIF_TYPE_FRAME && hif->type != HIF_TYPE_WIM &&
	    hif->type != HIF_TYPE_LOOPBACK) {
		ERR_HIF("MCP enqueue_skb failed: invalid HIF type (%d)",
			hif->type);
		WARN_ON_ONCE(true);
		return -EINVAL;
	}

	/* Check MCP workqueue before enqueuing to prevent orphaned SKBs */
	if (hdev->mcp_workqueue == NULL) {
		ERR_HIF("MCP enqueue_skb failed: mcp_workqueue is null");
		return -EINVAL;
	}

	/* Map HIF type to queue index:
	 * mcp_queue[0] = FRAME packets
	 * mcp_queue[1] = WIM commands (and LOOPBACK)
	 */
	if (hif->type == HIF_TYPE_FRAME) {
		/* Frames come straight from user space and drain only as the
		 * chip returns credit, so a stalled chip would let the queue
		 * grow without limit; refuse instead with -ENOBUFS. That error
		 * stops at netlink: the host library sends frames
		 * send-and-forget with auto-ack off, so the application is not
		 * told - the frame is dropped, not counted in hif_tx/mcp_tx,
		 * and the only trace is the frontend's rate-limited "Failed to
		 * transmit via MCP queue" error. (WIM requests wait for their
		 * reply, so queue[1] cannot pile up.) */
		if (NRC_MCP_FRAME_QUEUE_LEN(hdev) >= NRC_MCP_FRAME_QUEUE_MAX)
			return -ENOBUFS;
		skb_queue_tail(&hdev->mcp_queue[0], skb);
		DBG_HIF("MCP: Enqueued frame to queue[0], len=%d",
			NRC_MCP_FRAME_QUEUE_LEN(hdev));
	} else {
		/* WIM or LOOPBACK -> queue[1] */
		skb_queue_tail(&hdev->mcp_queue[1], skb);
		DBG_HIF("MCP: Enqueued WIM/LOOPBACK to queue[1], len=%d",
			NRC_MCP_WIM_QUEUE_LEN(hdev));
	}
	/* Counted once queued, so a refused frame is not */
	nrc_trx_stats_hif_tx();

	NRC_SKB_TRACK_QUEUE(hdev, skb, hif->type, false);

	/* Schedule MCP work if not already pending */
	if (atomic_cmpxchg(&hdev->mcp_queue_pending, 0, 1) == 0) {
		queue_work(hdev->mcp_workqueue, &hdev->mcp_work);
	}

	return 0;
}

/**
 * nrc_skb_append_tx_info - Appends tx meta data to the end of skb
 * @hdev: HIF device
 * @aid: AID of the destination station
 * @skb: frame to extend
 * @frame_injection: true for a frame injected from user space
 *
 * Return: the number of bytes appended, 0 if the skb could not be extended.
 */
static u32 nrc_skb_append_tx_info(struct nrc_hif_device *hdev, u16 aid,
				  struct sk_buff *skb, bool frame_injection)
{
	struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);
	struct frame_tx_info_param *p;

	if (skb_tailroom(skb) < tlv_len(sizeof(*p))) {
		if (pskb_expand_head(skb, 0, tlv_len(sizeof(*p)), GFP_ATOMIC)) {
			dev_err_ratelimited(hdev->dev,
					    "HIF TX no room for TX info, sent without it\n");
			return 0;
		}
	}

	p = nrc_wim_skb_add_tlv(skb, WIM_TLV_EXTRA_TX_INFO, sizeof(*p), NULL);
	p->use_rts = txi->control.use_rts;
	p->use_11b_protection = txi->control.use_cts_prot;
	p->short_preamble = txi->control.short_preamble;
	p->ampdu = !!(txi->flags & IEEE80211_TX_CTL_AMPDU);
	p->after_dtim = !!(txi->flags & IEEE80211_TX_CTL_SEND_AFTER_DTIM);
	p->no_ack = !!(txi->flags & IEEE80211_TX_CTL_NO_ACK);
	p->eosp = 0;
	/*
	 * mac80211 sets IEEE80211_TX_CTL_INJECTED on monitor (radiotap)
	 * injection. 5.8 to 5.11 also set it on control port frames (EAPOL),
	 * always together with the internal IEEE80211_TX_INTFL_NL80211_FRAME_TX,
	 * which the monitor path never sets; those must not go out unencrypted.
	 * From 5.12 they carry only IEEE80211_TX_INTFL_NL80211_FRAME_TX.
	 */
	p->inject = frame_injection ||
		    (txi->flags & (IEEE80211_TX_CTL_INJECTED |
				   IEEE80211_TX_INTFL_NL80211_FRAME_TX)) ==
		    IEEE80211_TX_CTL_INJECTED;
	p->aid = aid;

	VBS_HIF("tx info: aid=%u ampdu=%u noack=%u rts=%u 11b_prot=%u sp=%u inject=%u",
		p->aid, p->ampdu, p->no_ack, p->use_rts, p->use_11b_protection,
		p->short_preamble, p->inject);

	return tlv_len(sizeof(*p));
}

/*
 * Set the HIF subtype (and the AC for management and control) from the
 * 802.11 frame control. A frame type the firmware cannot take is counted
 * as a TX drop; the caller frees the frame.
 */
static int nrc_hif_frame_subtype(struct nrc_hif_device *hdev, struct hif *hif,
				 struct frame_hdr *fh, __le16 fc)
{
	if (ieee80211_is_data(fc)) {
		/* temporarily a BE hw_queue instead of the invalid value */
		hif->subtype = HIF_FRAME_SUB_DATA_BE;
		return 0;
	}
	if (ieee80211_is_mgmt(fc)) {
		hif->subtype = HIF_FRAME_SUB_MGMT;
	} else if (ieee80211_is_ctl(fc)) {
		hif->subtype = HIF_FRAME_SUB_CTRL;
	} else {
		NRC_HIF_STAT_ERR(hdev, tx_drop,
				 "HIF TX unsupported frame control 0x%04x, dropped",
				 le16_to_cpu(fc));
		return -EINVAL;
	}
	fh->flags.tx.ac = hif->vifindex == 0 ? 3 :
			  (hdev->hw_queues < 7 ? 5 : 9);
	return 0;
}

/**
 * nrc_xmit_injected_frame - transmit a injected 802.11 frame
 * @vif: interface to send on
 * @sta: destination station, or NULL
 * @skb: 802.11 frame
 *
 * Return: 0 on success, negative errno on failure.
 */
int nrc_xmit_injected_frame(struct ieee80211_vif *vif,
			    struct ieee80211_sta *sta, struct sk_buff *skb)
{
	struct ieee80211_hdr *hdr = (void *)skb->data;
	struct frame_hdr *fh;
	struct hif *hif;
	__le16 fc = hdr->frame_control;
	struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);
	int extra_len, ret = 0;
	int credit;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_HIF("HIF device not available, dropping injected frame");
		dev_kfree_skb_any(skb);
		return -ENODEV;
	}

	extra_len =
		nrc_skb_append_tx_info(hdev, (!!sta ? sta->aid : 0), skb, true);

	/* Prepend a HIF and frame header */
	hif = (void *)skb_push(skb, hdev->fw.info.tx_head_size);
	memset(hif, 0, hdev->fw.info.tx_head_size);
	hif->type = HIF_TYPE_FRAME;
	hif->len = skb->len - sizeof(*hif);
	hif->vifindex = hw_vifindex(vif);

	/* Validate HIF header after creation */
	VALIDATE_HIF_HEADER(skb, "nrc_xmit_injected_frame");

	/* Frame header */
	fh = (void *)(hif + 1);
	fh->info.tx.tlv_len = extra_len;
	fh->info.tx.cipher = WIM_CIPHER_TYPE_NONE;
	fh->flags.tx.ac = txi->hw_queue;

	if (nrc_hif_frame_subtype(hdev, hif, fh, fc)) {
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, false, false);
		return -EINVAL;
	}

	credit = DIV_ROUND_UP(skb->len, hdev->fw.info.buffer_size);
	DBG_TX("%s ac:%d, pend:%d, credit:%d", __func__, fh->flags.tx.ac,
	       atomic_read(&hdev->credit.tx_pend[fh->flags.tx.ac]), credit);
	atomic_add(credit, &hdev->credit.tx_pend[fh->flags.tx.ac]);
	ret = nrc_hif_enqueue_skb(hdev, skb);
	if (ret != 0) {
		nrc_hif_free_skb(hdev, skb);
	}

	return ret;
}

/**
 * nrc_xmit_wlan_frame - transmit a 802.11 frame
 * @vif_index: index of the interface to send on
 * @aid: AID of the destination station
 * @skb: 802.11 frame
 *
 * Return: 0 on success, negative errno on failure.
 */
int nrc_xmit_wlan_frame(s8 vif_index, u16 aid, struct sk_buff *skb)
{
	struct ieee80211_hdr *hdr = (void *)skb->data;
	struct frame_hdr *fh;
	struct hif *hifh;
	__le16 fc = hdr->frame_control;
	struct ieee80211_tx_info *txi = IEEE80211_SKB_CB(skb);
	struct ieee80211_key_conf *key = txi->control.hw_key;
	int extra_len, ret = 0;
	int credit;
	int crypto_tail_len = 0;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_HIF("HIF device not available, dropping frame");
		dev_kfree_skb_any(skb);
		return -ENODEV;
	}

	if (!hdev->nw) {
		nrc_hif_free_skb(hdev, skb);
		return -EINVAL;
	}

	if ((key && (key->flags & IEEE80211_KEY_FLAG_RESERVE_TAILROOM)) &&
	    (hdev->cap.cap_mask & WIM_SYSTEM_CAP_HWSEC_OFFL)) {
		switch (key->cipher) {
		case WLAN_CIPHER_SUITE_WEP40:
		case WLAN_CIPHER_SUITE_WEP104:
			crypto_tail_len = IEEE80211_WEP_ICV_LEN;
			break;
		case WLAN_CIPHER_SUITE_TKIP:
			crypto_tail_len = IEEE80211_TKIP_ICV_LEN;
			break;
		case WLAN_CIPHER_SUITE_CCMP:
			crypto_tail_len = IEEE80211_CCMP_MIC_LEN;
			break;
		case WLAN_CIPHER_SUITE_CCMP_256:
			crypto_tail_len = IEEE80211_CCMP_256_MIC_LEN;
			break;
		case WLAN_CIPHER_SUITE_GCMP:
			crypto_tail_len = IEEE80211_GCMP_MIC_LEN;
			break;
		case WLAN_CIPHER_SUITE_GCMP_256:
			crypto_tail_len = IEEE80211_GCMP_MIC_LEN;
			break;
		case WLAN_CIPHER_SUITE_BIP_GMAC_128:
			crypto_tail_len = IEEE80211_GMAC_PN_LEN;
			break;
		case WLAN_CIPHER_SUITE_BIP_GMAC_256:
			crypto_tail_len = IEEE80211_GMAC_PN_LEN;
			break;

		default:
			ERR_TX("Unknown cipher detected.(%d)", key->cipher);
		}
		skb_put(skb, crypto_tail_len);
	}

	extra_len = nrc_skb_append_tx_info(hdev, aid, skb, false);

	/* Prepend a HIF and frame header */
	hifh = (void *)skb_push(skb, hdev->fw.info.tx_head_size);
	memset(hifh, 0, hdev->fw.info.tx_head_size);
	hifh->type = HIF_TYPE_FRAME;
	hifh->len = skb->len - sizeof(*hifh);
	hifh->vifindex = vif_index;

	/* Validate HIF header after creation */
	VALIDATE_HIF_HEADER(skb, "nrc_xmit_wlan_frame");

	/* Frame header */
	fh = (void *)(hifh + 1);
	fh->info.tx.tlv_len = extra_len;
	fh->info.tx.cipher = WIM_CIPHER_TYPE_NONE;
	fh->flags.tx.ac = txi->hw_queue;

	if (key) {
		if (!ieee80211_has_protected(fc))
			DBG_HIF("Key found but protected frame bit is 0.");
		fh->info.tx.cipher = nrc_to_wim_cipher_type(key->cipher);
		if (fh->info.tx.cipher == (uint8_t)WIM_CIPHER_TYPE_INVALID) {
			if (ieee80211_has_protected(fc)) {
				DBG_STATE(
					"protected frame bit is 1 but invalid cipher type(%d).",
					key->cipher);
				/* Track FRAME SKB free (TX path failure) */
				NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME,
						   false, false);
				return ret;
			}
			fh->info.tx.cipher = WIM_CIPHER_TYPE_NONE;
		}
	}

	/*
	 * TODO:
	 * - vif index
	 */
	if (nrc_hif_frame_subtype(hdev, hifh, fh, fc)) {
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, false, false);
		return -EINVAL;
	}

	credit = DIV_ROUND_UP(skb->len, hdev->fw.info.buffer_size);
	DBG_TX("%s ac:%d, pend:%d, credit:%d", __func__, fh->flags.tx.ac,
	       atomic_read(&hdev->credit.tx_pend[fh->flags.tx.ac]), credit);
	atomic_add(credit, &hdev->credit.tx_pend[fh->flags.tx.ac]);

	if (IS_ARP(skb))
		DBG_TX("tx arp: vif=%d ac=%d len=%u protected=%d", vif_index,
		       fh->flags.tx.ac, skb->len, ieee80211_has_protected(fc));

	ret = nrc_hif_enqueue_skb(hdev, skb);
	if (ret != 0)
		nrc_hif_free_skb(hdev, skb);

	return ret;
}

/**
 * nrc_xmit_mcp_frame - transmit a MCP data frame
 * @subtype: HIF frame subtype
 * @skb: Socket buffer containing the frame data
 * @hif_header_included: true when @skb already starts with the HIF header
 *
 * Optimized transmission path for MCP frontend:
 * - No WLAN-specific processing (VIF, STA, IEEE80211)
 * - Power save handling in MCP work handler
 * - Uses dedicated MCP queue and workqueue
 * - Simplified HIF header construction
 * - MCP always uses vif_index=0
 *
 * Return: 0 on success, negative errno on failure.
 */
int nrc_xmit_mcp_frame(int subtype, struct sk_buff *skb,
		       bool hif_header_included)
{
	struct hif *hifh;
	int ret = 0;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		/* Error drop: no hdev available */
		NRC_SKB_TRACK_FREE(NULL, skb, -1, false, false);
		return -ENODEV;
	}

	if (hif_header_included) {
		/* HIF header already present - just validate */
		hifh = (struct hif *)skb->data;
		DBG_HIF("MCP TX: HIF header already included, subtype=%d len=%u",
			hifh->subtype, skb->len);
	} else {
		/* Add HIF header to frame */
		hifh = (void *)skb_push(skb, sizeof(*hifh));
		memset(hifh, 0, sizeof(*hifh));
		hifh->type = HIF_TYPE_FRAME;
		hifh->subtype = subtype;
		hifh->vifindex = 0; /* MCP always uses vif 0 */
		hifh->len = skb->len - sizeof(*hifh);
		hifh->flags = HIF_HEADER_CALC_CHECKSUM(hifh->type, hifh->len);

		DBG_HIF("MCP TX: subtype=%d len=%u", subtype, hifh->len);
	}

	/* Validate HIF header before enqueuing to MCP queue */
	VALIDATE_HIF_HEADER(skb, "nrc_xmit_mcp_frame");

	/* Enqueue to MCP-specific queue */
	ret = nrc_hif_enqueue_mcp_skb(hdev, skb);
	if (ret < 0) {
		nrc_hif_free_skb(hdev, skb);
	}

	return ret;
}

/* HAL Wrapper Functions for ops pattern consistency */
int nrc_hal_start(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	int ret;

	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return -EINVAL;
	}

	DBG_HIF("start()");

	if (hdev->started)
		return 0;

	ret = nrc_hif_ops_start();
	if (ret == 0) {
		hdev->started = true;

		ret = nrc_hal_claim_wake_line(hdev);
		if (ret) {
			nrc_hif_ops_stop();
			hdev->started = false;
		}
	}

	return ret;
}

/**
 * nrc_hal_claim_wake_line - Claim the host wake GPIO, driven active while running
 * @hdev: HIF device structure
 *
 * Return: 0 on success, negative errno on failure.
 */
int nrc_hal_claim_wake_line(struct nrc_hif_device *hdev)
{
	int wakeup_gpio = NRC_PARAM_POWER_SAVE_GPIO(hdev, 0);
	int ret;

	if (wakeup_gpio <= 0 ||
	    (NRC_PARAM_POWER_SAVE(hdev) < NRC_PS_DEEPSLEEP_TIM &&
	     !NRC_PARAM_IDLE_MODE(hdev)))
		return 0;

	if (!hdev->wakeup_gpio_allocated) {
		ret = nrc_hif_ops_gpio_alloc(wakeup_gpio, "nrc-wakeup");
		if (ret) {
			ERR_HIF("Failed to allocate wakeup GPIO %d: %d",
				wakeup_gpio, ret);
			return ret;
		}
		hdev->wakeup_gpio_allocated = true;
		INFO_HIF("Wakeup GPIO %d allocated", wakeup_gpio);
	}
	nrc_hif_ops_gpio_set(wakeup_gpio,
			     NRC_PARAM_POWER_SAVE_GPIO(hdev, 2) ? 1 : 0);
	return 0;
}

int nrc_hal_stop(struct nrc_hif_device *hdev)
{
	int ret;

	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return -EINVAL;
	}

	DBG_HIF("stop()");

	nrc_ps_twt_deinit(hdev);

	/* Ensure device is awake before stopping (HAL Master responsibility)
	 * This MUST be done before stopping operations to ensure physical signal can be sent.
	 * After this call, PS usage is considered finished. */
	if (hdev->started && !NRC_PS_IS_AWAKE(hdev)) {
		DBG_HIF("Device not awake before stop, requesting wake");
		nrc_ps_request_wake_sync(hdev, 2000,
					 NRC_PS_REASON_HAL_SHUTDOWN);
	}

	/* Now PS is finished and device is awake, we can safely free the GPIO */
	if (hdev->wakeup_gpio_allocated) {
		int wakeup_gpio = NRC_PARAM_POWER_SAVE_GPIO(hdev, 0);
		if (wakeup_gpio > 0) {
			/*
			 * The wake above left the line asserted, and a freed
			 * output keeps its level: the module would then wake
			 * right after every deep sleep entry for as long as the
			 * line stays unclaimed (e.g. a later run on another pin).
			 */
			nrc_ps_wake_gpio_release(hdev);
			nrc_hif_ops_gpio_free(wakeup_gpio);
			hdev->wakeup_gpio_allocated = false;
			INFO_HIF("Wakeup GPIO %d freed", wakeup_gpio);
		}
	}

	if (!hdev->started)
		return 0;

	/* Flush TX work queue before stopping */
	nrc_tx_flush_wq(hdev);

	hdev->started = false;

	ret = nrc_hif_ops_stop();
	/* no FW event (TWT_SERVICE/QUIET) can re-arm the TWT works now */
	nrc_ps_twt_deinit(hdev);
	return ret;
}

/* ===========================================================================
 * HIF Slot Management Functions
 * =========================================================================== */

/**
 * nrc_hif_set_slot_index - Set slot index directly in hdev
 * @hdev: HIF device structure
 * @slot_type: Slot type (TX_SLOT or RX_SLOT)
 * @index_type: Index type (SLOT_HEAD or SLOT_TAIL)
 * @value: Value to set
 */
void nrc_hif_set_slot_index(struct nrc_hif_device *hdev, int slot_type,
			    int index_type, int value)
{
	int old_value;

	if (!hdev || slot_type < 0 || slot_type > 1 || index_type < 0 ||
	    index_type > 1)
		return;

	if (index_type == SLOT_HEAD) {
		old_value = hdev->slot[slot_type].head;
		if (old_value != value) {
			DBG_SLOT("Set %s slot HEAD: %d -> %d (TAIL=%d)",
				 slot_type == 0 ? "TX" : "RX", old_value, value,
				 hdev->slot[slot_type].tail);
			hdev->slot[slot_type].head = value;
		}
	} else if (index_type == SLOT_TAIL) {
		old_value = hdev->slot[slot_type].tail;
		if (old_value != value) {
			DBG_SLOT("Set %s slot TAIL: %d -> %d (HEAD=%d)",
				 slot_type == 0 ? "TX" : "RX", old_value, value,
				 hdev->slot[slot_type].head);
			hdev->slot[slot_type].tail = value;
		}
	}
}

/**
 * nrc_hif_inc_slot_index - Increment slot index directly in hdev
 * @hdev: HIF device structure
 * @slot_type: Slot type (TX_SLOT or RX_SLOT)
 * @index_type: Index type (SLOT_HEAD or SLOT_TAIL)
 */
void nrc_hif_inc_slot_index(struct nrc_hif_device *hdev, int slot_type,
			    int index_type)
{
	if (!hdev || slot_type < 0 || slot_type > 1 || index_type < 0 ||
	    index_type > 1)
		return;

	if (index_type == SLOT_HEAD) {
		DBG_SLOT("Inc %s slot HEAD: %d -> %d (TAIL=%d)",
			 slot_type == 0 ? "TX" : "RX",
			 hdev->slot[slot_type].head,
			 hdev->slot[slot_type].head + 1,
			 hdev->slot[slot_type].tail);
		hdev->slot[slot_type].head++;
	} else if (index_type == SLOT_TAIL) {
		DBG_SLOT("Inc %s slot TAIL: %d -> %d (HEAD=%d)",
			 slot_type == 0 ? "TX" : "RX",
			 hdev->slot[slot_type].tail,
			 hdev->slot[slot_type].tail + 1,
			 hdev->slot[slot_type].head);
		hdev->slot[slot_type].tail++;
	}
}
