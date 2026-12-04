// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC Recovery - Error counting + FW watchdog → netlink → recoveryd
 */

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/workqueue.h>

#include "nrc-hif.h"
#include "nrc-hif-defs.h"
#include "nrc-build-config.h"
#include "nrc-debug-common.h"
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-recovery.h"
#include "nrc-debug.h"
#include "wim.h"

static const char *const nrc_recovery_err_names[] = {
	[NRC_RECOVERY_WIM_ERR]    = "wim_err",
	[NRC_RECOVERY_TX_ERR]     = "tx_err",
	[NRC_RECOVERY_WAKEUP_ERR] = "wakeup_err",
};

/* ── Error Counting ─────────────────────────────────────────────────── */

static void nrc_recovery_time_check_handler(struct work_struct *work)
{
	struct nrc_recovery *r =
		container_of(work, struct nrc_recovery, time_check_work.work);
	struct nrc_hif_device *hdev = r->hdev;

	if (!r->enabled || !r->total_err)
		return;

	WRN("recovery: time window expired (total_err=%u)", r->total_err);
	nrc_recovery_start(hdev, "time_window");
}

void nrc_recovery_init(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r;

	r = kzalloc(sizeof(*r), GFP_KERNEL);
	if (!r) {
		ERR("recovery: failed to alloc");
		return;
	}

	r->hdev = hdev;
	mutex_init(&r->lock);
	INIT_DELAYED_WORK(&r->time_check_work,
			  nrc_recovery_time_check_handler);
	r->enabled = true;
	hdev->recovery = r;
	INFO("recovery: init");
}

void nrc_recovery_reset(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r = hdev->recovery;

	if (!r)
		return;
	mutex_lock(&r->lock);
	r->in_recovery = false;
	memset(r->err, 0, sizeof(r->err));
	r->total_err = 0;
	mutex_unlock(&r->lock);
	INFO("recovery: reset");
}

/* Restart after nrc_recovery_disable(): clear the counters and count again */
void nrc_recovery_enable(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r = hdev->recovery;

	if (!r)
		return;
	mutex_lock(&r->lock);
	r->in_recovery = false;
	memset(r->err, 0, sizeof(r->err));
	r->total_err = 0;
	r->enabled = true;
	mutex_unlock(&r->lock);
	INFO("recovery: enable");
}

static void __nrc_recovery_disable(struct nrc_recovery *r)
{
	mutex_lock(&r->lock);
	r->enabled = false;
	r->in_recovery = false;
	memset(r->err, 0, sizeof(r->err));
	r->total_err = 0;
	mutex_unlock(&r->lock);
	/* enabled is checked under the lock before the work is armed, so it
	 * cannot be re-armed after this */
	cancel_delayed_work_sync(&r->time_check_work);
}

/*
 * Stop counting and triggering, but keep the state: TX work and WIM
 * waiters on other threads may still hold hdev->recovery while the HAL
 * stops. It is freed with the HIF device, in nrc_recovery_deinit().
 */
void nrc_recovery_disable(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r = hdev->recovery;

	if (!r)
		return;
	__nrc_recovery_disable(r);
	INFO("recovery: disable");
}

/* HIF device removal only, once nothing can reach hdev->recovery */
void nrc_recovery_deinit(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r = hdev->recovery;

	if (!r)
		return;
	__nrc_recovery_disable(r);
	hdev->recovery = NULL;
	kfree(r);
	INFO("recovery: deinit");
}

/**
 * nrc_recovery_start - Trigger recovery via HAL→Frontend→netlink
 * @hdev: HIF device
 * @reason: why recovery is started (logged)
 */
void nrc_recovery_start(struct nrc_hif_device *hdev, const char *reason)
{
	struct nrc_recovery *r = hdev->recovery;
	struct nrc_hal_event_data event;
	enum NRC_DRV_STATE state;

	if (!r)
		return;

	state = (enum NRC_DRV_STATE)atomic_read(&hdev->drv_state);
	if (state != NRC_DRV_RUNNING && state != NRC_DRV_PS) {
		DBG_STATE("recovery: skip (drv_state=%s, reason=%s)",
			  nrc_drv_state_str(state), reason);
		return;
	}

	mutex_lock(&r->lock);
	if (!r->enabled || r->in_recovery) {
		mutex_unlock(&r->lock);
		return;
	}
	r->in_recovery = true;
	r->recovery_count++;
	r->last_recovery_jiffies = jiffies;
	mutex_unlock(&r->lock);

	/* Drop any pending time-window check: we are triggering now. Must be
	 * the async cancel - nrc_recovery_start() also runs from inside
	 * time_check_work itself (the "time_window" path), and the _sync
	 * variant would then wait for the very work it is running on,
	 * deadlocking that worker and, behind it, any cancel_delayed_work_sync
	 * on the same work (e.g. nrc_recovery_disable in nrc_nw_stop). */
	cancel_delayed_work(&r->time_check_work);

	ERR("recovery: TRIGGERED #%u (reason=%s) "
		"wim=%u tx=%u wake=%u total=%u",
		r->recovery_count, reason,
		r->err[NRC_RECOVERY_WIM_ERR],
		r->err[NRC_RECOVERY_TX_ERR],
		r->err[NRC_RECOVERY_WAKEUP_ERR],
		r->total_err);

	memset(&event, 0, sizeof(event));
	event.type = NRC_HAL_EVT_RECOVERY_TRIGGER;
	event.frontend_type = NRC_FRONTEND_WLAN;
	event.data = (void *)reason;
	event.data_len = strlen(reason) + 1;
	nrc_hal_trigger_event(&event);

	/* Clear in_recovery after event dispatch (synchronous) so
	 * future triggers can fire if this recovery attempt fails.
	 */
	mutex_lock(&r->lock);
	r->in_recovery = false;
	mutex_unlock(&r->lock);
}

void nrc_recovery_inc(struct nrc_hif_device *hdev,
		      enum nrc_recovery_err_type type)
{
	struct nrc_recovery *r = hdev->recovery;
	const char *reason = NULL;

	if (!r || type >= NRC_RECOVERY_ERR_MAX)
		return;

	/* enabled and the time-window arm under the lock, so that
	 * nrc_recovery_disable() leaves nothing armed behind it */
	mutex_lock(&r->lock);
	if (!r->enabled) {
		mutex_unlock(&r->lock);
		return;
	}
	r->err[type]++;
	r->total_err++;

	WRN("recovery: %s++ (%u), total=%u",
		 nrc_recovery_err_names[type], r->err[type], r->total_err);

	if (r->err[type] > NRC_RECOVERY_ERR_THRESHOLD)
		reason = nrc_recovery_err_names[type];
	else if (r->total_err > NRC_RECOVERY_TOTAL_THRESHOLD)
		reason = "total_err";
	else if (NRC_RECOVERY_TIME_WINDOW_MS)
		mod_delayed_work(system_wq, &r->time_check_work,
				 msecs_to_jiffies(NRC_RECOVERY_TIME_WINDOW_MS));
	mutex_unlock(&r->lock);

	/* Takes the lock itself */
	if (reason)
		nrc_recovery_start(hdev, reason);
}

void nrc_recovery_zero(struct nrc_hif_device *hdev,
		       enum nrc_recovery_err_type type)
{
	struct nrc_recovery *r = hdev->recovery;
	bool idle;

	/* Called on every successful TX/WIM: skip the lock when nothing counts */
	if (!r || type >= NRC_RECOVERY_ERR_MAX || !READ_ONCE(r->err[type]))
		return;

	mutex_lock(&r->lock);
	if (!r->enabled || !r->err[type]) {
		mutex_unlock(&r->lock);
		return;
	}
	r->total_err = (r->total_err >= r->err[type]) ?
		       r->total_err - r->err[type] : 0;
	r->err[type] = 0;
	idle = !r->total_err;
	mutex_unlock(&r->lock);

	if (idle)
		cancel_delayed_work_sync(&r->time_check_work);
}

void nrc_recovery_show(struct nrc_hif_device *hdev)
{
	struct nrc_recovery *r = hdev->recovery;

	if (!r) {
		INFO("recovery: not initialized");
		return;
	}
	INFO("recovery: enabled=%d in_recovery=%d count=%u "
		 "wim=%u tx=%u wake=%u total=%u",
		 r->enabled, r->in_recovery, r->recovery_count,
		 r->err[NRC_RECOVERY_WIM_ERR],
		 r->err[NRC_RECOVERY_TX_ERR],
		 r->err[NRC_RECOVERY_WAKEUP_ERR],
		 r->total_err);
}

/* ── FW Watchdog (WDT) ──────────────────────────────────────────────
 * Two timers: poll_timer (period/2) sends keep-alive, wdt (period)
 * barks if no RX. Every RX calls wdt_kick() to reset both.
 * ─────────────────────────────────────────────────────────────────── */

static void nrc_recovery_wdt_trigger(struct work_struct *work)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (hdev)
		nrc_recovery_start(hdev, "wdt_bark");
}

static void nrc_recovery_wdt_bark(struct timer_list *t)
{
	struct nrc_recovery_wdt *wdt = from_timer(wdt, t, wdt);

	if (!READ_ONCE(wdt->enable) || READ_ONCE(wdt->suspended))
		return;

	ERR("recovery: FW alive check failed! FW unresponsive");
	queue_work(system_wq, &wdt->work);
}

static void nrc_recovery_wdt_poll_work(struct work_struct *work)
{
	struct nrc_recovery_wdt *wdt =
		container_of(work, struct nrc_recovery_wdt, poll_work);

	if (wdt->enable && !wdt->suspended)
		nrc_wim_send_cmd(WIM_CMD_KEEP_ALIVE, GFP_KERNEL);
}

static void nrc_recovery_wdt_poll(struct timer_list *t)
{
	struct nrc_recovery_wdt *wdt = from_timer(wdt, t, poll_timer);

	if (!READ_ONCE(wdt->enable) || READ_ONCE(wdt->suspended))
		return;

	queue_work(system_wq, &wdt->poll_work);
}

/*
 * The watchdog lives as long as hdev: nrc_nw_stop() only disables it and
 * nrc_recovery_wdt_deinit() frees it at HAL removal. TX completion, the RX
 * thread, PS and debugfs take hdev->recovery_wdt without any other lock, so
 * freeing it while the driver stops left them a dangling pointer.
 *
 * wdt->lock covers enable/suspended and the mod_timer() calls, so that once
 * disable or suspend has taken it, nobody re-arms a timer behind it.
 * del_timer_sync() and cancel_work_sync() run outside the lock.
 */
void nrc_recovery_wdt_init(struct nrc_hif_device *hdev, int period_ms)
{
	struct nrc_recovery_wdt *wdt;

	if (hdev->recovery_wdt)
		return;

	wdt = kzalloc(sizeof(*wdt), GFP_KERNEL);
	if (!wdt) {
		ERR("recovery: failed to alloc FW alive check");
		return;
	}

	spin_lock_init(&wdt->lock);
	wdt->enable = true;
	wdt->period = period_ms;
	timer_setup(&wdt->wdt, nrc_recovery_wdt_bark, 0);
	timer_setup(&wdt->poll_timer, nrc_recovery_wdt_poll, 0);
	INIT_WORK(&wdt->work, nrc_recovery_wdt_trigger);
	INIT_WORK(&wdt->poll_work, nrc_recovery_wdt_poll_work);
	hdev->recovery_wdt = wdt;
	INFO("recovery: FW alive check init (period=%dms)", period_ms);
}

/**
 * nrc_recovery_wdt_enable - Re-enable the watchdog on a restart
 * @hdev: HIF device
 *
 * The FW has just started, so it is awake: clear a suspend left over from
 * before the stop. The caller kicks the timers.
 */
void nrc_recovery_wdt_enable(struct nrc_hif_device *hdev)
{
	struct nrc_recovery_wdt *wdt = hdev ? hdev->recovery_wdt : NULL;
	unsigned long flags;

	if (!wdt)
		return;

	spin_lock_irqsave(&wdt->lock, flags);
	wdt->enable = true;
	wdt->suspended = false;
	spin_unlock_irqrestore(&wdt->lock, flags);
	INFO("recovery: FW alive check enabled");
}

/**
 * nrc_recovery_wdt_disable - Stop the watchdog without freeing it
 * @hdev: HIF device
 *
 * After this returns no timer is pending, no bark or keep-alive work is
 * running and none will be queued until nrc_recovery_wdt_enable().
 */
void nrc_recovery_wdt_disable(struct nrc_hif_device *hdev)
{
	struct nrc_recovery_wdt *wdt = hdev ? hdev->recovery_wdt : NULL;
	unsigned long flags;

	if (!wdt)
		return;

	spin_lock_irqsave(&wdt->lock, flags);
	wdt->enable = false;
	spin_unlock_irqrestore(&wdt->lock, flags);

	/* Timers before works: a running bark/poll may still queue its work */
	del_timer_sync(&wdt->wdt);
	del_timer_sync(&wdt->poll_timer);
	cancel_work_sync(&wdt->work);
	cancel_work_sync(&wdt->poll_work);
	INFO("recovery: FW alive check disabled");
}

void nrc_recovery_wdt_kick(struct nrc_hif_device *hdev)
{
	struct nrc_recovery_wdt *wdt;
	unsigned long flags;

	if (!hdev)
		return;
	wdt = hdev->recovery_wdt;
	if (!wdt)
		return;

	spin_lock_irqsave(&wdt->lock, flags);
	if (wdt->enable && !wdt->suspended) {
		mod_timer(&wdt->wdt, jiffies + msecs_to_jiffies(wdt->period));
		mod_timer(&wdt->poll_timer,
			  jiffies + msecs_to_jiffies(wdt->period / 2));
	}
	spin_unlock_irqrestore(&wdt->lock, flags);
}

void nrc_recovery_wdt_set_suspended(struct nrc_hif_device *hdev, bool suspend)
{
	struct nrc_recovery_wdt *wdt;
	unsigned long flags;

	if (!hdev)
		return;
	wdt = hdev->recovery_wdt;
	if (!wdt || !wdt->enable) {
		if (suspend)
			DBG_PS("recovery: FW alive check not active, skip suspend");
		return;
	}

	/* Disabled since the check above: leave it alone */
	spin_lock_irqsave(&wdt->lock, flags);
	if (wdt->enable)
		wdt->suspended = suspend;
	spin_unlock_irqrestore(&wdt->lock, flags);
	if (suspend) {
		del_timer_sync(&wdt->wdt);
		del_timer_sync(&wdt->poll_timer);
		DBG_PS("recovery: FW alive check suspended (PS sleep)");
	} else {
		nrc_recovery_wdt_kick(hdev);
		DBG_PS("recovery: FW alive check resumed");
	}
}

/**
 * nrc_recovery_wdt_deinit - Free the watchdog at HAL removal
 * @hdev: HIF device
 *
 * Called from nrc_hal_hdev_cleanup(), after every frontend has stopped the
 * driver and the debugfs files are gone.
 */
void nrc_recovery_wdt_deinit(struct nrc_hif_device *hdev)
{
	struct nrc_recovery_wdt *wdt = hdev ? hdev->recovery_wdt : NULL;

	if (!wdt)
		return;

	nrc_recovery_wdt_disable(hdev);
	hdev->recovery_wdt = NULL;
	kfree(wdt);
	INFO("recovery: FW alive check cleared");
}
