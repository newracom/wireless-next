// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * NRC Power Save Module
 *
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

#include <linux/kernel.h>
#include <linux/slab.h>
#include <linux/module.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/workqueue.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <linux/pm.h>
#include <linux/types.h>

#include "nrc.h"
#include "nrc-hif.h"
#include "nrc-ps-common.h"
#include "hif.h"
#include "wim.h"
#include "nrc-ps.h"
#include "nrc-ps-twt.h"
#include "nrc-tx.h"
#include "nrc-fw.h"
#include "nrc-hal-core-callback.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-debug.h"

#include "nrc-debug-common.h"

#include "nrc-recovery.h"

/*
 * ============================================================================
 * PS Timing Recording Functions (for debugfs monitoring)
 * ============================================================================
 */

/**
 * nrc_ps_record_event - Record PS timing event for debugfs
 * @hdev: HIF device structure
 * @is_sleep: true for sleep event, false for wake event
 * @reason: Reason for event
 * @timeout_ms: Timeout value (for sleep events)
 */
static void nrc_ps_record_event(struct nrc_hif_device *hdev, bool is_sleep,
				enum NRC_PS_REASON reason, u64 timeout_ms)
{
	struct nrc_ps_timing_event *event;
	unsigned long flags;
	int idx;

	if (!hdev)
		return;

	spin_lock_irqsave(&hdev->ps.lock, flags);

	idx = hdev->ps.history_idx;
	event = &hdev->ps.history[idx];

	event->timestamp = ktime_get_real();
	event->state = hdev->ps.state;
	event->mode = hdev->ps.mode;
	event->reason = reason;
	event->timeout_ms = timeout_ms;
	event->is_sleep = is_sleep;

	/* Update last event info */
	if (is_sleep) {
		hdev->ps.last_sleep_time = event->timestamp;
		hdev->ps.last_sleep_timeout_ms = timeout_ms;
		hdev->ps.last_sleep_reason = reason;
	} else {
		hdev->ps.last_wake_time = event->timestamp;
		hdev->ps.last_wake_reason = reason;
	}

	/* Advance circular buffer index */
	hdev->ps.history_idx = (idx + 1) % NRC_PS_HISTORY_SIZE;
	hdev->ps.history_count++;

	spin_unlock_irqrestore(&hdev->ps.lock, flags);
}

/*
 * ============================================================================
 * Wake Watchdog
 * ============================================================================
 *
 * WAKING has no exit of its own when the wake is asynchronous (TX path,
 * passive 0xDC). If no 0xEC follows — the wake line is not wired to the
 * module, or a reloaded image never reports — the state machine would stay in
 * WAKING for good with the wake line asserted, and every later wake request
 * would be a no-op, so TX would stall until the interface is torn down.
 * The watchdog falls back to SLEEP and releases the line, so the next
 * request asserts it again from the inactive level.
 */

static void nrc_ps_wake_wd_work(struct work_struct *work);
static DECLARE_DELAYED_WORK(nrc_ps_wake_wd, nrc_ps_wake_wd_work);
/* A 0xDC reload was handed over and its image has not reported since */
static bool nrc_ps_reload_unanswered;

/**
 * nrc_ps_wake_gpio_release - Drive the host wake line to its inactive level
 * @hdev: HIF device structure
 */
void nrc_ps_wake_gpio_release(struct nrc_hif_device *hdev)
{
	int active_high;

	if (!hdev || !hdev->wakeup_gpio_allocated)
		return;

	active_high = NRC_PARAM_POWER_SAVE_GPIO(hdev, 2);
	nrc_hif_ops_gpio_set(NRC_PARAM_POWER_SAVE_GPIO(hdev, 0),
			     active_high ? 0 : 1);
}

/**
 * nrc_ps_wake_wd_kick - Restart the wake watchdog while WAKING
 * @hdev: HIF device structure
 * @reloaded: a 0xDC firmware reload has just been handed over
 */
void nrc_ps_wake_wd_kick(struct nrc_hif_device *hdev, bool reloaded)
{
	if (!hdev || !NRC_PS_IS_WAKING(hdev))
		return;

	if (reloaded)
		WRITE_ONCE(nrc_ps_reload_unanswered, true);
	mod_delayed_work(system_wq, &nrc_ps_wake_wd,
			 msecs_to_jiffies(NRC_PS_WAKE_STEP_MS));
}

/**
 * nrc_ps_wake_wd_cancel_sync - Stop the wake watchdog (HIF teardown)
 */
void nrc_ps_wake_wd_cancel_sync(void)
{
	cancel_delayed_work_sync(&nrc_ps_wake_wd);
}

static void nrc_ps_wake_wd_work(struct work_struct *work)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_ps_event_data event_data = {
		.event = NRC_PS_EVT_TIMEOUT,
		.mode = NRC_PS_NONE,
	};
	enum NRC_PS_REASON reason;
	bool reloaded;

	if (!hdev || NRC_DRV_IS_STOPPED(hdev) || !NRC_PS_IS_WAKING(hdev))
		return;

	reason = hdev->ps.pending_wake_reason;
	reloaded = READ_ONCE(nrc_ps_reload_unanswered);

	/* WAKING -> SLEEP; anything else means FW_READY won the race */
	if (nrc_ps_handle_event(hdev, &event_data) != -ETIMEDOUT)
		return;

	nrc_ps_wake_gpio_release(hdev);

	/* Read the target only now: SPI errors are quiet in SLEEP */
	ERR_PS("No FW_READY %d ms into wake (%s, %s, fw=%d hw=%s) - line released",
	       NRC_PS_WAKE_STEP_MS, nrc_ps_reason_str(reason),
	       reloaded ? "0xDC reload unanswered" : "no 0xDC",
	       atomic_read(&hdev->fw.state),
	       nrc_fw_state_str(nrc_hif_ops_fw_state()));

	/*
	 * A reloaded image that never reports is a FW fault. A wake the target
	 * did not answer (line not wired, TIM/listen interval not yet due) is
	 * not: the queued frames simply wait for the next 0xDC.
	 */
	if (reloaded)
		nrc_recovery_inc(hdev, NRC_RECOVERY_WAKEUP_ERR);

	/* Frames still queued ask again, from the inactive level */
	if (NRC_QUEUE_HAS_DATA(hdev) || NRC_MCP_QUEUE_HAS_DATA(hdev)) {
		usleep_range(1000, 2000);
		nrc_ps_request_wake(hdev, NRC_PS_REASON_HAL_TX_WAKEUP);
	}
}

/*
 * ============================================================================
 * Power Save State Machine Implementation
 * ============================================================================
 *
 * State Transition Table:
 *
 *   Current State    Event           Next State     Action
 *   -------------    -----           ----------     ------
 *   WAKE            SLEEP_REQ       SLEEPING       WIM already sent; HW executing sleep
 *   WAKE            WAKE_REQ        WAKE           No-op (already awake)
 *   SLEEPING        SLEEP_DONE      SLEEP          Complete sleep
 *   SLEEPING        WAKE_REQ        SLEEPING       Held (wake_pending): no GPIO in
 *                                                  a sleep entry; woken after it
 *   SLEEPING        SLEEP_FAIL      WAKE           Abort sleep (unused: WIM failure stays WAKE)
 *   SLEEPING        TIMEOUT         WAKE           Timeout recovery
 *   SLEEP           WAKE_REQ        WAKING         Toggle GPIO
 *   SLEEP           SLEEP_REQ       SLEEP          No-op (already asleep)
 *   WAKING          FW_READY        WAKE           Complete wake
 *   WAKING          TIMEOUT         SLEEP          Timeout recovery (wake watchdog,
 *                                                  sync wake, failed reload)
 *   WAKING          WAKE_REQ        WAKING         No-op (already waking)
 *
 * NOTE: SLEEP_REQ event is fired AFTER nrc_wim_set_ps_sync() succeeds.
 *       This ensures SLEEPING state means "WIM delivered, waiting for HW sleep".
 *       TX work never blocks the PS WIM itself.
 */

/**
 * nrc_ps_handle_event - Handle PS state machine event
 * @hdev: HIF device structure
 * @event_data: Event data with type, mode, timeout, reason
 *
 * Single entry point for all PS state transitions.
 * Uses spinlock for atomic state changes.
 *
 * Returns: 0 on success, 1 if no-op, NRC_PS_WAKE_DEFERRED for a wake held
 * until the sleep entry ends, negative error code on failure
 */
int nrc_ps_handle_event(struct nrc_hif_device *hdev,
			struct nrc_ps_event_data *event_data)
{
	enum NRC_PS_STATE old_state, new_state;
	enum NRC_PS_EVENT event;
	unsigned long flags;
	int ret = 0;

	if (!hdev || !event_data)
		return -EINVAL;

	event = event_data->event;

	spin_lock_irqsave(&hdev->ps.lock, flags);

	old_state = hdev->ps.state;
	new_state = old_state; /* Default: no change */

	switch (old_state) {
	case NRC_PS_STATE_WAKE:
		if (event == NRC_PS_EVT_SLEEP_REQ) {
			new_state = NRC_PS_STATE_SLEEPING;
			hdev->ps.sleeping_start_jiffies = jiffies;
		} else if (event == NRC_PS_EVT_WAKE_REQ) {
			/* Already awake */
			VBS_PS("Already awake, ignoring wake request");
			ret = 1;
		}
		break;

	case NRC_PS_STATE_SLEEPING:
		if (event == NRC_PS_EVT_SLEEP_DONE) {
			/* Always transition to SLEEP first to maintain state consistency */
			new_state = NRC_PS_STATE_SLEEP;
			hdev->ps.mode = event_data->mode;
			NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_PS);
		} else if (event == NRC_PS_EVT_SLEEP_FAIL ||
			   event == NRC_PS_EVT_TIMEOUT) {
			/*
			 * In deep sleep modes (TIM and NonTIM), a fail/timeout here often
			 * means the chip already woke autonomously (0xDC) before the poll
			 * could confirm sleep. The IRQ handler owns FW reload recovery.
			 */
			if (NRC_PS_IS_DEEPSLEEP(hdev)) {
				VBS_PS("Sleep transition check bypassed (event=%s, ps=%s) - deep sleep wake race",
				       nrc_ps_event_str(event),
				       nrc_ps_state_str(old_state));
			} else {
				ERR_PS("Sleep transition failed (event=%s, ps=%s, drv=%s)",
				       nrc_ps_event_str(event),
				       nrc_ps_state_str(old_state),
				       NRC_DRV_STATE_STR(hdev));
			}
			/* wake_pending stays for the retry: served after SLEEP_DONE */
			new_state = NRC_PS_STATE_WAKE;
			hdev->ps.mode = NRC_PS_NONE;
			ret = (event == NRC_PS_EVT_TIMEOUT) ? -ETIMEDOUT : -EIO;
		} else if (event == NRC_PS_EVT_WAKE_REQ) {
			/*
			 * TX data arrived during sleep transition - set pending flag.
			 * The wake follows SLEEP_DONE; the wakeup GPIO must not be
			 * raised while the target is entering sleep.
			 */
			hdev->ps.wake_pending = true;
			DBG_PS("Wake req during SLEEPING - %s",
			       nrc_ps_reason_str(event_data->reason));
			ret = NRC_PS_WAKE_DEFERRED;
		}
		break;

	case NRC_PS_STATE_SLEEP:
		if (event == NRC_PS_EVT_WAKE_REQ) {
			new_state = NRC_PS_STATE_WAKING;
			hdev->ps.wake_pending = true;
		} else if (event == NRC_PS_EVT_FW_READY) {
			/* Target woke up spontaneously (e.g., beacon, data) */
			new_state = NRC_PS_STATE_WAKE;
			hdev->ps.mode = NRC_PS_NONE;
			hdev->ps.wake_pending = false;
			NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_RUNNING);
		} else if (event == NRC_PS_EVT_SLEEP_REQ) {
			/* Already asleep */
			VBS_PS("Already asleep, ignoring sleep request");
			ret = 1;
		}
		break;

	case NRC_PS_STATE_WAKING:
		if (event == NRC_PS_EVT_FW_READY) {
			new_state = NRC_PS_STATE_WAKE;
			hdev->ps.mode = NRC_PS_NONE;
			hdev->ps.wake_pending = false;
			NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_RUNNING);
		} else if (event == NRC_PS_EVT_TIMEOUT) {
			/* On timeout, return to SLEEP state so next wake request can retry */
			new_state = NRC_PS_STATE_SLEEP;
			hdev->ps.mode = NRC_PS_NONE;
			hdev->ps.wake_pending = false;
			ERR_PS("Wake timeout, reverting to SLEEP");
			ret = -ETIMEDOUT;
		} else if (event == NRC_PS_EVT_WAKE_REQ) {
			/* Already waking */
			VBS_PS("Already waking, ignoring wake request");
			ret = 1;
		}
		break;

	default:
		ERR_PS("Invalid PS state: %d", old_state);
		ret = -EINVAL;
		break;
	}

	if (new_state != old_state) {
		nrc_ps_write_state(&hdev->ps, new_state);

		/* Every WAKING gets a deadline (see Wake Watchdog) */
		if (new_state == NRC_PS_STATE_WAKING)
			mod_delayed_work(system_wq, &nrc_ps_wake_wd,
					 msecs_to_jiffies(NRC_PS_WAKE_STEP_MS));
		else if (old_state == NRC_PS_STATE_WAKING)
			cancel_delayed_work(&nrc_ps_wake_wd);
		if (new_state == NRC_PS_STATE_WAKE &&
		    event == NRC_PS_EVT_FW_READY)
			WRITE_ONCE(nrc_ps_reload_unanswered, false);

		/* Simplified state transition log */
		DBG_PS("%s: %s → %s (%s, %s)", nrc_ps_event_str(event),
		       nrc_ps_state_str(old_state), nrc_ps_state_str(new_state),
		       nrc_ps_mode_str(event_data->mode),
		       nrc_ps_reason_str(event_data->reason));

	}

	spin_unlock_irqrestore(&hdev->ps.lock, flags);

	return ret;
}

/**
 * nrc_ps_request_wake - Request wake from atomic context
 * @hdev: HIF device structure
 * @reason: Reason for wake request
 *
 * Safe to call from atomic context (TX tasklet). Raises the wakeup GPIO at
 * once, except during a sleep entry (SLEEPING): the wake is held and done when
 * the entry ends (nrc_hal_ps_request_sleep()).
 *
 * Returns: 0 if the wake started or is held, 1 if already awake/waking,
 * negative on error
 */
int nrc_ps_request_wake(struct nrc_hif_device *hdev, enum NRC_PS_REASON reason)
{
	struct nrc_ps_event_data event_data = {
		.event = NRC_PS_EVT_WAKE_REQ,
		.mode = NRC_PS_NONE,
		.timeout_ms = 0,
		.reason = reason,
	};
	int ret;
	int wakeup_gpio;
	int active_high;

	if (!hdev)
		return -EINVAL;

	/* Store reason for debugfs logging */
	hdev->ps.pending_wake_reason = reason;

	ret = nrc_ps_handle_event(hdev, &event_data);

	/* Held until the sleep entry ends: nrc_hal_ps_request_sleep() wakes */
	if (ret == NRC_PS_WAKE_DEFERRED)
		return 0;

	/* If state transitioned to WAKING, toggle GPIO to wake device */
	if (ret == 0) {
		/*
		 * Skip GPIO toggle for passive wake (TARGET_FW_READY)
		 * In passive wake, FW initiates wake itself and sends IRQ 0xDC
		 * GPIO toggle is only needed for active wake (host-initiated)
		 */
		if (reason == NRC_PS_REASON_TARGET_FW_READY) {
			VBS_PS("Passive wake detected, skipping GPIO toggle (FW already waking)");
		} else {
			/*
			 * Note: No need to call nrc_hif_ops_rx_thread_resume() here
			 * SPI IRQ handler will automatically unpark RX thread when
			 * FW_READY_FROM_PS interrupt (0xEC) is received
			 */
			int active_value;

			if (READ_ONCE(hdev->ps.twt_session))
				hdev->ps.twt_stats.host_wake++;
			wakeup_gpio = NRC_PARAM_POWER_SAVE_GPIO(hdev, 0);
			active_high = NRC_PARAM_POWER_SAVE_GPIO(hdev, 2);
			active_value = active_high ? 1 : 0;
			VBS_PS("Wakeup GPIO %d → %d (wake)", wakeup_gpio,
			       active_value);
			nrc_hif_ops_gpio_set(wakeup_gpio, active_value);
		}
	} else if (ret == 1) {
		VBS_PS("Already wake, skip (%s)", nrc_ps_reason_str(reason));
	} else {
		ERR_PS("Wake req fail (%s): %d", nrc_ps_reason_str(reason),
		       ret);
	}

	return ret;
}

/**
 * nrc_ps_request_wake_sync - Synchronous wake with timeout
 * @hdev: HIF device structure
 * @timeout_ms: Timeout in milliseconds
 * @reason: Reason for wake request
 *
 * Must be called from sleepable context.
 * Calls nrc_ps_request_wake() then waits for completion.
 *
 * Returns: 0 on success, negative on timeout/error
 */
int nrc_ps_request_wake_sync(struct nrc_hif_device *hdev, int timeout_ms,
			     enum NRC_PS_REASON reason)
{
	int ret;
	ktime_t cur_time, elapsed;
	unsigned int elapsed_msecs;

	/* Add delay if device recently entered sleep */
	cur_time = ktime_get_boottime();
	elapsed = ktime_sub(cur_time, hdev->ps_time);
	elapsed_msecs = ktime_to_ms(elapsed);

	if (elapsed_msecs < TARGET_MAX_TIME_TO_FALL_ASLEEP) {
		VBS_PS("Delaying wake by %u ms",
		       TARGET_MAX_TIME_TO_FALL_ASLEEP - elapsed_msecs);
		msleep(TARGET_MAX_TIME_TO_FALL_ASLEEP - elapsed_msecs);
	}

	/* Trigger async wake (state machine + GPIO toggle) */
	ret = nrc_ps_request_wake(hdev, reason);
	if (ret != 0) {
		/* Already awake/waking or error */
		return ret > 0 ? 0 : ret;
	}

	/* Wait for FW_READY completion */
	if (timeout_ms > 0) {
		if (wait_for_completion_timeout(&hdev->wake_done,
						msecs_to_jiffies(timeout_ms)) ==
		    0) {
			struct nrc_ps_event_data timeout_event = {
				.event = NRC_PS_EVT_TIMEOUT,
			};
			ERR_PS("TIMEOUT(%dms) waiting for FW_READY! Target failed to wake up.",
			       timeout_ms);
			if (nrc_ps_handle_event(hdev, &timeout_event) ==
			    -ETIMEDOUT)
				nrc_ps_wake_gpio_release(hdev);
			nrc_recovery_inc(hdev, NRC_RECOVERY_WAKEUP_ERR);
			return -ETIMEDOUT;
		}
	}

	DBG_PS("Sync wake done (%d, %s)", timeout_ms,
	       nrc_ps_reason_str(reason));

	nrc_recovery_zero(hdev, NRC_RECOVERY_WAKEUP_ERR);
	return 0;
}

/* hand what queued up while the PS path held TX to the TX workers */
static void nrc_ps_kick_tx(struct nrc_hif_device *hdev)
{
	if (NRC_QUEUE_HAS_DATA(hdev)) {
		queue_work(hdev->workqueue, &hdev->work);
	}
	if (NRC_MCP_QUEUE_HAS_DATA(hdev)) {
		if (atomic_cmpxchg(&hdev->mcp_queue_pending, 0, 1) == 0) {
			VBS_PS("Wake done: trigger MCP TX work (queue0=%d, queue1=%d)",
			       NRC_MCP_FRAME_QUEUE_LEN(hdev),
			       NRC_MCP_WIM_QUEUE_LEN(hdev));
			queue_work(hdev->mcp_workqueue, &hdev->mcp_work);
		} else {
			VBS_PS("Wake done: MCP work already pending");
		}
	}
}

/**
 * nrc_ps_handle_fw_ready - Handle FW_READY_FROM_PS interrupt
 *
 * Called by FW_READY_FROM_PS interrupt handler (IRQ 0xEC or 0x11).
 * Updates PS state machine from WAKING/SLEEP to WAKE and signals completion.
 *
 * Note: PS_READY (0x11) is sent by the target in two distinct scenarios:
 *   1. Sleep entry confirmation (SLEEPING state): target acknowledges it has
 *      entered power save. In this case the state machine has no transition
 *      for FW_READY and stays in SLEEPING. Do NOT signal wake_done here to
 *      avoid a stale completion that would make the next
 *      wait_for_completion_timeout() return prematurely.
 *   2. Auto FW reboot wake (SLEEP/WAKING state): target woke without a prior
 *      0xDC/FW-download cycle. State transitions to WAKE normally.
 */
void nrc_ps_handle_fw_ready(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_ps_event_data event_data = {
		.event = NRC_PS_EVT_FW_READY,
		.mode = NRC_PS_NONE,
	};

	/* Update state machine - transitions PS state to WAKE (if applicable) */
	nrc_ps_handle_event(hdev, &event_data);

	/*
	 * Only signal wake completion if the state machine actually transitioned
	 * to WAKE. If state is still SLEEPING (PS_READY during sleep-entry race),
	 * skip complete_all() to prevent a stale completion that would cause
	 * the next nrc_ps_request_wake_sync() to return before the device wakes.
	 */
	if (hdev->ps.state != NRC_PS_STATE_WAKE) {
		VBS_PS("FW_READY in non-WAKE state (%s), skip wake_done signal",
		       NRC_PS_STATE_STR(hdev));
		return;
	}

	/* Record wake event for debugfs monitoring */
	/* Use pending_wake_reason if set, otherwise default to TARGET_FW_READY */
	nrc_ps_record_event(hdev, false,
			    hdev->ps.pending_wake_reason ?
				    hdev->ps.pending_wake_reason :
				    NRC_PS_REASON_TARGET_FW_READY,
			    0);

	/* Resume WDT after wake */
	nrc_recovery_wdt_set_suspended(hdev, false);

	/* Signal completion for synchronous waiters */
	complete_all(&hdev->wake_done);

	/* Clear pending wake reason */
	hdev->ps.pending_wake_reason = 0;

	/* Process queued HAL frames - both WLAN and MCP */
	nrc_ps_kick_tx(hdev);
}

/*
 * ============================================================================
 * HAL Master PS Operations
 * ============================================================================
 */

#define NUM_WIM_SEND 5
#define NUM_PS_WAIT 10 /* ms */

/**
 * nrc_ps_wait_device_sleep - Wait for target to enter sleep mode
 * @hdev: HIF device structure
 *
 * Polls the device status via backend ops to confirm sleep entry.
 * Since the driver is in SLEEPING state, SPI ACK failures are handled quietly.
 *
 * Returns: 0 on success, 1 on FW reset, -EIO when FW refused, -ETIMEDOUT
 */
static int nrc_ps_wait_device_sleep(struct nrc_hif_device *hdev)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(NRC_PS_SLEEP_CONFIRM_MS);
	int j, done_ps;

	VBS_PS("Polling sleep confirmation...");

	for (j = 0; time_before(jiffies, deadline); j++) {
		usleep_range(NUM_PS_WAIT * 1000, NUM_PS_WAIT * 1000 + 1000);

		done_ps = nrc_hif_ops_check_sleep();
		if (done_ps == 2) {
			WARN_PS("FW failed to enter PS (polled %d times)", j + 1);
			return -EIO;
		}
		if (done_ps > 0) {
			/*
			 * 3: FW reset detected (TARGET_NOTI_REQUEST_FW_DOWNLOAD, not ready)
			 * 4: FW reset detected (TARGET_NOTI_REQUEST_FW_DOWNLOAD, ROM ready)
			 *
			 * In NonTIM mode this is the normal wake path: the device autonomously
			 * reboots to ROM and requests FW download on every wake cycle.
			 * Log as DBG for NonTIM, WARN otherwise (unexpected in TIM/modem sleep).
			 */
			if (done_ps == 3 || done_ps == 4) {
				if (NRC_PS_IS_DEEPSLEEP(hdev))
					DBG_PS("Deep sleep wake detected (0xDC, result=%d) - TIM/NonTIM normal path",
					       done_ps);
				else
					WARN_PS("FW reset detected during PS operation (result=%d)",
						done_ps);
				return 1;
			}
			VBS_PS("Sleep confirmed (polled %d times, result=%d)",
			       j + 1, done_ps);
			return 0;
		} else if (done_ps < 0) {
			/*
			 * In deep sleep modes, the target may shut down the SPI interface
			 * immediately after receiving the WIM command.
			 * If we get an SPI error (-EIO) while in SLEEPING state,
			 * we should treat it as a successful sleep entry.
			 */
			VBS_PS("SPI access failed during sleep polling (ret=%d) - assuming device is asleep",
			       done_ps);
			return 0;
		}
	}

	return -ETIMEDOUT;
}

/* FW reload time on a wake (measured ~1.3 s): a TWT sleep timer ends this early */
#define NRC_TWT_FW_WAKE_LEAD_MS 1500
/* one wake request of nrc_hal_ps_hold_awake() */
#define NRC_PS_HOLD_WAKE_MS 2000

/**
 * nrc_hal_ps_request_sleep - Request sleep mode (HAL Master)
 * @mode: Power save mode
 * @timeout: Sleep duration in ms
 * @wowlan: WoWLAN configuration (optional)
 * @reason: Reason for PS mode change
 *
 * Handles complete sleep sequence including state machine and HW operations.
 * A deep sleep in a STA TWT session is sent as Non-TIM with a timer to the
 * next SP.
 *
 * Returns: 0 asleep (or already in this mode); refused for now, not a
 * failure: -EBUSY a command holds the device awake, -EAGAIN STA TWT (in an
 * SP or within NRC_TWT_SP_GUARD_MS of the next one); other negative errno:
 * the sleep entry failed
 */
int nrc_hal_ps_request_sleep(enum NRC_PS_MODE mode, u64 timeout,
			     struct cfg80211_wowlan *wowlan,
			     enum NRC_PS_REASON reason)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_ps_event_data event_data;
	int ret = -EIO;
	int wakeup_gpio;
	int active_high;
	unsigned long flags;
	int i;

	if (!hdev)
		return -ENODEV;

	/* a command holds the device awake (nrc_hal_ps_hold_awake) */
	if (mode >= NRC_PS_DEEPSLEEP_TIM && atomic_read(&hdev->ps.hold_awake))
		return -EBUSY;

	/* TWT session: Non-TIM, outside an SP and not just before the next one */
	if (mode >= NRC_PS_DEEPSLEEP_TIM && READ_ONCE(hdev->ps.twt_session)) {
		/* one reading for the check and the timer */
		long left;

		/* the FW already sleeps to the next SP: nothing to reconfigure */
		if (hdev->ps.state == NRC_PS_STATE_SLEEP &&
		    hdev->ps.mode == NRC_PS_DEEPSLEEP_NONTIM) {
			VBS_PS("TWT: already in Non-TIM sleep, skip");
			return 0;
		}
		left = nrc_ps_twt_sleep_left(hdev);

		if (left < (long)msecs_to_jiffies(NRC_TWT_SP_GUARD_MS)) {
			hdev->ps.twt_stats.sleep_held++;
			return -EAGAIN;
		}
		mode = NRC_PS_DEEPSLEEP_NONTIM;
		/*
		 * The FW times a TWT sleep to the next SP itself. The timer here
		 * (0 = none, e.g. power_save=TIM) wakes it for that SP even when
		 * its TWT sleep path is not taken. >= 500 ms by the guard.
		 */
		timeout = jiffies_to_msecs(left) - NRC_TWT_FW_WAKE_LEAD_MS;
	}

	/* Check if already asleep */
	if (hdev->ps.state == NRC_PS_STATE_SLEEP) {
		if (hdev->ps.mode != mode ||
		    hdev->ps.last_sleep_timeout_ms != (u64)timeout) {
			INFO_PS("PS reconfig in sleep: %s(%llu) -> %s(%llu), waking",
				nrc_ps_mode_str(hdev->ps.mode),
				hdev->ps.last_sleep_timeout_ms,
				nrc_ps_mode_str(mode), (u64)timeout);
			ret = nrc_ps_request_wake_sync(
				hdev, 5000,
				NRC_PS_REASON_HAL_PS_RECONFIG);
			if (ret < 0) {
				ERR_PS("Wake for reconfig failed (ret=%d)",
				       ret);
				return ret;
			}
		} else {
			VBS_PS("Already in sleep state, skip");
			return 0;
		}
	}

	/* Reject PS if FW is not running */
	if ((int)atomic_read(&hdev->fw.state) != NRC_FW_ACTIVE) {
		ERR_PS("FW not active (state=%d), cannot enter PS",
		       (int)atomic_read(&hdev->fw.state));
		return -EIO;
	}

	/* Prepare wake completion for future wake request */
	reinit_completion(&hdev->wake_done);

	/* Flush pending TX work before touching HW */
	nrc_tx_flush_wq(hdev);

	/* Set wakeup pin for deep sleep modes (before WIM command) */
	if (mode >= NRC_PS_DEEPSLEEP_TIM) {
		int inactive_value;
		wakeup_gpio = NRC_PARAM_POWER_SAVE_GPIO(hdev, 0);
		active_high = NRC_PARAM_POWER_SAVE_GPIO(hdev, 2);
		inactive_value = active_high ? 0 : 1;
		VBS_PS("Wakeup GPIO %d → %d (sleep)", wakeup_gpio,
		       inactive_value);
		nrc_hif_ops_gpio_set(wakeup_gpio, inactive_value);
	}

	/* a wake held in an earlier request is stale; one held in a retry below stays */
	WRITE_ONCE(hdev->ps.wake_pending, false);

	/* Initialization for state transitions */
	event_data.mode = mode;
	event_data.timeout_ms = (int)timeout;
	event_data.reason = reason;

	for (i = 0; i < NUM_WIM_SEND; i++) {
		/* 1. Send WIM PS command while still in WAKE state. */
		ret = nrc_wim_set_ps(hdev, mode, timeout, wowlan);
		if (ret < 0) {
			WARN_PS("Failed to send PS WIM (ret=%d, try=%d/%d)",
				ret, i + 1, NUM_WIM_SEND);
			continue;
		}

		/* 2. CRITICAL: Wait for the TX workqueue to actually transmit the
		 * WIM command over the SPI bus while we are still in WAKE state.
		 * If we change to SLEEPING before this, the TX worker will
		 * requeue the WIM command instead of sending it.
		 */
		nrc_tx_flush_wq(hdev);

		/* 3. Transition to SLEEPING state.
		 * Now that the command is physically sent, we can safely enter
		 * SLEEPING to handle subsequent SPI ACK failures quietly.
		 */
		event_data.event = NRC_PS_EVT_SLEEP_REQ;
		nrc_ps_handle_event(hdev, &event_data);

		/* 4. Wait/Poll for target to enter sleep mode */
		ret = nrc_ps_wait_device_sleep(hdev);
		if (ret == 0) {
			/* Success: target is confirmed to be in sleep */
			goto sleep_done;
		} else if (ret == 1) {
			/*
			 * FW reset detected during sleep polling
			 * (TARGET_NOTI_REQUEST_FW_DOWNLOAD, result=3/4).
			 *
			 * This is the normal NonTIM wake path: device exits deep
			 * sleep, reboots to ROM, and requests FW download via 0xDC
			 * notification. The IRQ handler (nrc_hal_handle_request_fw_
			 * download) is the designated owner of FW reload for this
			 * event and its work item is already queued.
			 *
			 * Do NOT call nrc_fw_reload() here — doing so races with
			 * the IRQ path on NRC_FW_LOADING state, causing the PS
			 * path's fw_wait_ready(3s) to time out while the IRQ path
			 * is blocked (EBUSY), resulting in periodic false
			 * "FW download completed but verification failed" errors.
			 */
			event_data.event = NRC_PS_EVT_SLEEP_FAIL;
			nrc_ps_handle_event(hdev, &event_data);
			return -EIO;
		}

		/* 4. Refused or no answer: a resend would queue behind the first in FW */
		event_data.event = NRC_PS_EVT_SLEEP_FAIL;
		nrc_ps_handle_event(hdev, &event_data);
		break;
	}

	/* back in WAKE: the wake line goes back to its active level */
	if (mode >= NRC_PS_DEEPSLEEP_TIM)
		nrc_hif_ops_gpio_set(NRC_PARAM_POWER_SAVE_GPIO(hdev, 0),
				     NRC_PARAM_POWER_SAVE_GPIO(hdev, 2) ? 1 : 0);
	nrc_ps_kick_tx(hdev);
	ERR_PS("Sleep %s (%s, %d tries)", ret == -EIO ? "refused" : "timeout",
	       nrc_ps_mode_str(mode), i < NUM_WIM_SEND ? i + 1 : i);
	/* the device stays awake: serve a wake held during the entry */
	if (READ_ONCE(hdev->ps.wake_pending)) {
		complete_all(&hdev->wake_done);
		if (nrc_hif_queue_has_sendable(hdev))
			queue_work(hdev->workqueue, &hdev->work);
	}
	return ret == -EIO ? -EIO : -ETIMEDOUT;

sleep_done:
	/* the TX worker forced WAKE meanwhile, but the FW slept: wake it the regular way */
	spin_lock_irqsave(&hdev->ps.lock, flags);
	if (hdev->ps.state == NRC_PS_STATE_WAKE) {
		nrc_ps_write_state(&hdev->ps, NRC_PS_STATE_SLEEPING);
		hdev->ps.sleeping_start_jiffies = jiffies;
		hdev->ps.wake_pending = true;
	}
	spin_unlock_irqrestore(&hdev->ps.lock, flags);

	/* a TWT sleep is counted once the target is asleep */
	if (mode >= NRC_PS_DEEPSLEEP_TIM && READ_ONCE(hdev->ps.twt_session))
		hdev->ps.twt_stats.sleep++;
	/* Handle mode-specific operations after confirmed sleep */
	if (mode == NRC_PS_MODEMSLEEP) {
		hdev->ps.modem_enabled = true;
	} else if (mode >= NRC_PS_DEEPSLEEP_TIM) {
		nrc_hif_ops_rx_thread_suspend();
	}

	/* Suspend WDT during sleep to prevent keep-alive TX waking target */
	nrc_recovery_wdt_set_suspended(hdev, true);

	/* Final transition to SLEEP state */
	event_data.event = NRC_PS_EVT_SLEEP_DONE;
	nrc_ps_handle_event(hdev, &event_data);

	/* Record precise timing after target enters PS */
	hdev->ps_time = ktime_get_boottime();

	/* Record sleep event for debugfs monitoring */
	nrc_ps_record_event(hdev, true, reason, timeout);

	/* Check if immediate wake is needed */
	if (hdev->ps.wake_pending || nrc_hif_queue_has_sendable(hdev) ||
	    NRC_MCP_QUEUE_HAS_DATA(hdev)) {
		DBG_PS("Immediate wake (wp=%d, wlan=%d, mcp=%d)",
		       hdev->ps.wake_pending,
		       NRC_FRAME_QUEUE_LEN(hdev) + NRC_WIM_QUEUE_LEN(hdev),
		       NRC_MCP_FRAME_QUEUE_LEN(hdev) +
			       NRC_MCP_WIM_QUEUE_LEN(hdev));
		nrc_ps_request_wake(hdev, hdev->ps.pending_wake_reason ?
						  hdev->ps.pending_wake_reason :
						  NRC_PS_REASON_HAL_TX_WAKEUP);
	}

	return 0;
}

/**
 * nrc_hal_ps_request_wake - Request wake from sleep (HAL Master)
 * @timeout_ms: Timeout in ms (0 for async)
 * @reason: Reason for wake
 *
 * Handles complete wake sequence including state machine and HW operations.
 * Returns: 0 on success, negative on failure
 */
int nrc_hal_ps_request_wake(int timeout_ms, enum NRC_PS_REASON reason)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev)
		return -ENODEV;

	/* WLAN frontend already logged wake request with reason text */

	/* Store wake reason for later use in wake_target_done */
	hdev->ps.pending_wake_reason = reason;

	/* Check if already awake */
	if (hdev->ps.state == NRC_PS_STATE_WAKE &&
	    hdev->ps.mode == NRC_PS_NONE) {
		VBS_PS("Already awake, skip");
		return 0;
	}

	/* Use existing wake functions which handle state machine */
	if (timeout_ms == 0) {
		return nrc_ps_request_wake(hdev, reason);
	}

	return nrc_ps_request_wake_sync(hdev, timeout_ms, reason);
}

/**
 * nrc_hal_ps_request_tx_wake - Wake for frames queued in a TXQ (async)
 * @mgmt: management frames (never wait for a TWT SP)
 *
 * In a STA TWT session data waits for the next SP: the FW wakes for it.
 *
 * Return: 0 wake started, held during a sleep entry or not needed; 1 already
 * waking or data held for the SP; negative errno on failure.
 */
int nrc_hal_ps_request_tx_wake(bool mgmt)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev)
		return -ENODEV;

	if (!mgmt && NRC_PS_IS_ASLEEP(hdev) && nrc_ps_twt_hold_tx(hdev)) {
		hdev->ps.twt_stats.wake_held++;
		return 1;
	}
	return nrc_hal_ps_request_wake(0, mgmt ? NRC_PS_REASON_DRV_TX_MGMT :
						 NRC_PS_REASON_DRV_TX_WAKEUP);
}

/**
 * nrc_hal_ps_sleep_allowed - A sleep request would be taken now
 *
 * Checked by a frontend before it prepares a sleep (stops its queues): no
 * command holds the device awake and, in a STA TWT session, the SP timing
 * allows it (nrc_ps_twt_hold_sleep).
 *
 * Return: true when a sleep request is taken now.
 */
bool nrc_hal_ps_sleep_allowed(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	return hdev && !atomic_read(&hdev->ps.hold_awake) &&
	       !nrc_ps_twt_hold_sleep(hdev);
}

/* the device runs: drv_state alone stays RUNNING during a sleep entry */
static bool nrc_ps_hold_running(struct nrc_hif_device *hdev)
{
	return !NRC_DRV_IS_NOT_RUNNING(hdev) && NRC_PS_IS_AWAKE(hdev);
}

/**
 * nrc_hal_ps_hold_awake - Wake the device and keep it awake for a command
 * @timeout_ms: deadline for starting wakes (one wake may add NRC_PS_HOLD_WAKE_MS)
 * @reason: wake reason
 *
 * A wake request is not enough for a device in a sleep entry (SLEEPING) or in
 * a wake (WAKING): wait for RUNNING, waking it again if the sleep entry
 * completed. Deep-sleep requests are refused until nrc_hal_ps_release_awake();
 * every call needs one release, also on failure.
 *
 * Return: 0 when the device runs, -ENODEV when it is not started, -EIO when
 * it does not run in time.
 */
int nrc_hal_ps_hold_awake(int timeout_ms, enum NRC_PS_REASON reason)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	unsigned long start = jiffies;
	unsigned long end = start + msecs_to_jiffies(timeout_ms);

	if (!hdev)
		return -ENODEV;

	atomic_inc(&hdev->ps.hold_awake);
	while (!nrc_ps_hold_running(hdev) && NRC_DRV_IS_STARTED(hdev)) {
		long left = (long)(end - jiffies);

		if (left <= 0)
			break;
		/* only SLEEP takes a wake: SLEEPING and WAKING end by themselves */
		if (NRC_PS_IS_ASLEEP(hdev))
			nrc_hal_ps_request_wake(NRC_PS_HOLD_WAKE_MS, reason);
		else
			wait_event_timeout(hdev->ps.state_wq,
					   nrc_ps_hold_running(hdev) ||
					   !NRC_DRV_IS_STARTED(hdev) ||
					   NRC_PS_IS_ASLEEP(hdev),
					   left);
	}
	if (nrc_ps_hold_running(hdev))
		return 0;
	/* not started (interface down): the command itself fails */
	if (!NRC_DRV_IS_STARTED(hdev))
		return -ENODEV;
	ERR_PS("device not running after %u ms for a command (drv=%s ps=%s)",
	       jiffies_to_msecs(jiffies - start), NRC_DRV_STATE_STR(hdev),
	       NRC_PS_STATE_STR(hdev));
	return -EIO;
}

/**
 * nrc_hal_ps_release_awake - End a nrc_hal_ps_hold_awake()
 */
void nrc_hal_ps_release_awake(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (hdev && atomic_dec_if_positive(&hdev->ps.hold_awake) < 0)
		WARN_PS("PS awake hold released without a hold");
}

/*
 * ============================================================================
 * STA TWT session: SP-scheduled Non-TIM sleep
 * ============================================================================
 * The FW reports each SP (TWT_SERVICE at its start, TWT_QUIET at its end) and,
 * asked to sleep Non-TIM, sleeps until the next SP. Each wake clears its PS
 * mode, so the host asks again once per SP, and only where the FW can take
 * it. A TWT agreement this STA asked for (twt_sp / twt_int set) runs a
 * session; SP notifications without one are ignored, or uplink would be
 * held for nothing:
 * - sleep is requested at each SP end: TWT_QUIET asks the frontend
 *   (NRC_HAL_EVT_PS_SLEEP_NOW). After a host wake between SPs the normal
 *   idle request puts it back to sleep, unless the next SP is within
 *   NRC_TWT_SP_GUARD_MS: then it stays awake for that SP. Requests inside an
 *   SP are refused; a TIM request is sent as Non-TIM (TIM sleep does not wake
 *   for the SP).
 * - data waits in queue[0] for the SP: it neither wakes the chip nor goes out
 *   between SPs. Management frames, WIMs and other wakes are not held.
 * - the SP ends at TWT_QUIET, or at TWT_SERVICE + twt_sp + 50 ms if that
 *   notification is lost.
 * - no SP within two intervals after the SP end (TWT stopped in the FW) ends
 *   the session.
 */
#define NRC_TWT_QUIET_GRACE_MS 50
static void nrc_ps_twt_end(struct nrc_hif_device *hdev)
{
	WRITE_ONCE(hdev->ps.twt_session, false);
	WRITE_ONCE(hdev->ps.twt_in_sp, false);
}

/* the frontend makes its PS mode request now */
static void nrc_ps_twt_sleep_now(void)
{
	struct nrc_hal_event_data event;

	memset(&event, 0, sizeof(event));
	event.type = NRC_HAL_EVT_PS_SLEEP_NOW;
	event.frontend_type = NRC_FRONTEND_WLAN;
	nrc_hal_trigger_event(&event);
}

static void nrc_ps_twt_watch_work(struct work_struct *work)
{
	struct delayed_work *dw = to_delayed_work(work);
	struct nrc_hif_device *hdev;

	hdev = container_of(dw, struct nrc_hif_device, ps.twt_watch);

	if (!READ_ONCE(hdev->ps.twt_session))
		return;

	nrc_ps_twt_end(hdev);
	hdev->ps.twt_stats.no_sp++;
	INFO_PS("TWT: no SP within 2 intervals, uplink no longer held");

	/* held data: wake for it (the wake re-arms the idle timer) */
	if (NRC_PS_IS_ASLEEP(hdev)) {
		nrc_ps_request_wake(hdev, NRC_PS_REASON_HAL_TWT_NO_SP);
		return;
	}
	/* awake: send it, and ask again for a sleep refused for the lost SP */
	if (NRC_FRAME_QUEUE_LEN(hdev))
		queue_work(hdev->workqueue, &hdev->work);
	nrc_ps_twt_sleep_now();
}

/* SP end (TWT_QUIET or its timeout): sleep allowed, and asked for now */
static void nrc_ps_twt_sp_done(struct nrc_hif_device *hdev, bool quiet)
{
	unsigned long flags, watch;
	u32 sp_ms;
	bool in_sp;

	/* exactly once per SP: TWT_QUIET and the timeout may both come */
	spin_lock_irqsave(&hdev->ps.lock, flags);
	in_sp = hdev->ps.twt_in_sp;
	hdev->ps.twt_in_sp = false;
	spin_unlock_irqrestore(&hdev->ps.lock, flags);
	if (!in_sp || !READ_ONCE(hdev->ps.twt_session))
		return;

	sp_ms = jiffies_to_msecs(jiffies - hdev->ps.twt_sp_start);
	hdev->ps.twt_stats.sp_ms_max = max(hdev->ps.twt_stats.sp_ms_max, sp_ms);
	if (!quiet) {
		hdev->ps.twt_stats.quiet_lost++;
		WARN_PS("TWT: no TWT_QUIET for the SP, ended by time");
	}
	/* SP watchdog: two intervals */
	watch = 2 * nrc_ps_twt_interval(hdev);
	if (watch)
		mod_delayed_work(system_wq, &hdev->ps.twt_watch, watch);

	nrc_ps_twt_sleep_now();
}

static void nrc_ps_twt_sp_end_work(struct work_struct *work)
{
	nrc_ps_twt_sp_done(container_of(to_delayed_work(work),
					struct nrc_hif_device, ps.twt_sp_end),
			   false);
}

void nrc_ps_twt_init(struct nrc_hif_device *hdev)
{
	INIT_DELAYED_WORK(&hdev->ps.twt_watch, nrc_ps_twt_watch_work);
	INIT_DELAYED_WORK(&hdev->ps.twt_sp_end, nrc_ps_twt_sp_end_work);
}

/**
 * nrc_hal_ps_twt_enable - STA TWT PS allowed or not (frontend VIF state)
 * @enable: one associated STA VIF and no other VIF
 *
 * A session starts only while enabled and power save is on. Disabling ends a
 * running session (disassociation, another VIF added, HW restart) and sends
 * what was held for an SP.
 */
void nrc_hal_ps_twt_enable(bool enable)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	unsigned long flags;
	bool was_session;

	if (!hdev)
		return;
	/* with nrc_ps_twt_sp(): no session starts after this has ended it */
	spin_lock_irqsave(&hdev->ps.lock, flags);
	was_session = hdev->ps.twt_session;
	WRITE_ONCE(hdev->ps.twt_allowed, enable);
	if (!enable) {
		nrc_ps_twt_end(hdev);
		/* the next association agrees its own interval */
		WRITE_ONCE(hdev->ps.twt_iv, 0);
	}
	spin_unlock_irqrestore(&hdev->ps.lock, flags);
	if (enable)
		return;
	cancel_delayed_work(&hdev->ps.twt_watch);
	cancel_delayed_work(&hdev->ps.twt_sp_end);
	if (!was_session)
		return;

	/* what was held for an SP goes now (e.g. the deauth of a disconnect) */
	if (NRC_PS_IS_ASLEEP(hdev))
		nrc_ps_request_wake(hdev, NRC_PS_REASON_HAL_TWT_STOP);
	else if (NRC_FRAME_QUEUE_LEN(hdev))
		queue_work(hdev->workqueue, &hdev->work);
}

/*
 * nrc_ps_twt_deinit - End STA TWT PS and its works (HAL stop)
 *
 * No new session after this (allowed again by the frontend on the next
 * association). twt_sp_end may re-arm twt_watch, so it is cancelled first;
 * nrc_hal_stop() calls this again once FW events have stopped.
 */
void nrc_ps_twt_deinit(struct nrc_hif_device *hdev)
{
	WRITE_ONCE(hdev->ps.twt_allowed, false);
	nrc_ps_twt_end(hdev);
	WRITE_ONCE(hdev->ps.twt_iv, 0);
	cancel_delayed_work_sync(&hdev->ps.twt_sp_end);
	cancel_delayed_work_sync(&hdev->ps.twt_watch);
}

/* nrc_ps_twt_sp - TWT_SERVICE (start) / TWT_QUIET (end) from the FW */
void nrc_ps_twt_sp(struct nrc_hif_device *hdev, bool start)
{
	unsigned int interval_ms, sp_ms;
	unsigned long sp_end, flags, now;

	if (!hdev || !(hdev->params->twt_sp || hdev->params->twt_int))
		return;

	if (!start) {
		/* also sent when the FW stops TWT: then no SP is open */
		cancel_delayed_work(&hdev->ps.twt_sp_end);
		nrc_ps_twt_sp_done(hdev, true);
		return;
	}

	/* no session: a VIF state without TWT PS, or power save off */
	if (!READ_ONCE(hdev->ps.twt_allowed) || !NRC_PARAM_POWER_SAVE(hdev))
		return;

	/* no sleep fits between two SPs: no session, nothing held for nothing */
	interval_ms = jiffies_to_msecs(nrc_ps_twt_interval(hdev));
	sp_ms = div_u64(hdev->params->twt_sp, USEC_PER_MSEC);
	if (interval_ms <= sp_ms + NRC_TWT_SP_GUARD_MS) {
		static bool told;

		if (!told) {
			told = true;
			WARN_PS("TWT: interval %u ms leaves no sleep after a %u ms SP, no TWT PS",
				interval_ms, sp_ms);
		}
		return;
	}

	/* with nrc_hal_ps_twt_enable(false): allowed is read again under the lock */
	spin_lock_irqsave(&hdev->ps.lock, flags);
	if (!hdev->ps.twt_allowed) {
		spin_unlock_irqrestore(&hdev->ps.lock, flags);
		return;
	}
	now = jiffies;
	if (hdev->ps.twt_session) {
		unsigned long d = now - hdev->ps.twt_sp_start;

		hdev->ps.twt_stats.period_ms = jiffies_to_msecs(d);
		/* a spacing within one SP is a repeated TWT_SERVICE */
		if (d > msecs_to_jiffies(sp_ms) &&
		    (!hdev->ps.twt_iv || d < hdev->ps.twt_iv))
			WRITE_ONCE(hdev->ps.twt_iv, d);
	}
	WRITE_ONCE(hdev->ps.twt_sp_start, now);
	WRITE_ONCE(hdev->ps.twt_in_sp, true);
	WRITE_ONCE(hdev->ps.twt_session, true);
	spin_unlock_irqrestore(&hdev->ps.lock, flags);
	cancel_delayed_work(&hdev->ps.twt_watch);
	hdev->ps.twt_stats.sp++;
	sp_end = msecs_to_jiffies(sp_ms + NRC_TWT_QUIET_GRACE_MS);
	mod_delayed_work(system_wq, &hdev->ps.twt_sp_end, sp_end);
	/* data held for this SP goes out now */
	if (NRC_FRAME_QUEUE_LEN(hdev))
		queue_work(hdev->workqueue, &hdev->work);
}
