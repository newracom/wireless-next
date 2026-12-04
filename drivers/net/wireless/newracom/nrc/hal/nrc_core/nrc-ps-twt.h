/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * STA TWT session policy of the HAL core: TX hold and sleep timing.
 * HAL-internal; the frontends use the nrc_hal_ops PS/TX ops.
 */

#ifndef _NRC_PS_TWT_H_
#define _NRC_PS_TWT_H_

#include "nrc-hif.h"

/*
 * STA TWT session: no sleep inside an SP, nor within NRC_TWT_SP_GUARD_MS of the
 * next one: the FW wakes ~1.3 s ahead of an SP to reload, so a sleep closer
 * to it is short or fails. The STA then stays awake for that SP instead of a
 * sleep/wake toggle.
 */
#define NRC_TWT_SP_GUARD_MS 2000

/* STA TWT session outside its SP: data waits in queue[0] for the SP */
static inline bool nrc_ps_twt_hold_tx(struct nrc_hif_device *hdev)
{
	return READ_ONCE(hdev->ps.twt_session) &&
	       !READ_ONCE(hdev->ps.twt_in_sp);
}

/*
 * SP interval (jiffies): the agreed one, which the AP may dictate other than
 * twt_int, as seen from the FW (the shortest TWT_SERVICE spacing in this
 * association; a missed SP only lengthens a spacing); twt_int before that.
 */
static inline unsigned long nrc_ps_twt_interval(struct nrc_hif_device *hdev)
{
	unsigned long iv = READ_ONCE(hdev->ps.twt_iv);

	return iv ? iv :
		    msecs_to_jiffies(div_u64(hdev->params->twt_int, USEC_PER_MSEC));
}

/*
 * Expected start of the next SP (jiffies): last TWT_SERVICE + interval; after
 * a missed SP the returned value is moved on by whole intervals, so the STA
 * can sleep again instead of waiting for the session watchdog.
 */
static inline unsigned long nrc_ps_twt_next_sp(struct nrc_hif_device *hdev)
{
	unsigned long iv = nrc_ps_twt_interval(hdev);
	unsigned long next = READ_ONCE(hdev->ps.twt_sp_start) + iv;

	if (iv && time_after(jiffies, next))
		next += ((jiffies - next) / iv + 1) * iv;
	return next;
}

/* time left for a sleep before the next SP (jiffies), -1 inside an SP */
static inline long nrc_ps_twt_sleep_left(struct nrc_hif_device *hdev)
{
	if (READ_ONCE(hdev->ps.twt_in_sp))
		return -1;
	return (long)(nrc_ps_twt_next_sp(hdev) - jiffies);
}

/* STA TWT session: a sleep request is not taken now (see NRC_TWT_SP_GUARD_MS) */
static inline bool nrc_ps_twt_hold_sleep(struct nrc_hif_device *hdev)
{
	return READ_ONCE(hdev->ps.twt_session) &&
	       nrc_ps_twt_sleep_left(hdev) <
		       (long)msecs_to_jiffies(NRC_TWT_SP_GUARD_MS);
}

/* queue[0] holds a management frame: it and the data ahead of it are not held */
static inline bool nrc_hif_queue_has_mgmt(struct nrc_hif_device *hdev)
{
	struct sk_buff *skb;
	unsigned long flags;
	bool mgmt = false;

	spin_lock_irqsave(&hdev->queue[0].lock, flags);
	skb_queue_walk(&hdev->queue[0], skb) {
		if (((struct hif *)skb->data)->subtype == HIF_FRAME_SUB_MGMT) {
			mgmt = true;
			break;
		}
	}
	spin_unlock_irqrestore(&hdev->queue[0].lock, flags);
	return mgmt;
}

/* queued frames/WIMs that can go now (data held for a TWT SP excluded) */
static inline bool nrc_hif_queue_has_sendable(struct nrc_hif_device *hdev)
{
	if (!skb_queue_empty(&hdev->queue[1]))
		return true;
	if (skb_queue_empty(&hdev->queue[0]))
		return false;
	return !nrc_ps_twt_hold_tx(hdev) || nrc_hif_queue_has_mgmt(hdev);
}

#endif /* _NRC_PS_TWT_H_ */
