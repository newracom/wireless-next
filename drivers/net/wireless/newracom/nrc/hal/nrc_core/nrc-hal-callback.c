// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC HAL Callback Implementation
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/srcu.h>
#include <linux/vmalloc.h>
#include <linux/devcoredump.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-backend-hif-callback.h"
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-wim-types.h"

/* Local module headers */
#include "wim.h"
#include "nrc-debug.h"
#include "nrc-ps.h"
#include "nrc-fw.h"
#include "nrc-recovery.h"
#include "nrc-trx-stats.h"
#include "hif.h"

/*
 * Frontend callbacks, one per frontend type. Dispatch runs a callback inside
 * an SRCU read section (any context but NMI) and unregistering waits for that
 * section to end, so a frontend that has unregistered may free what its
 * handlers use. The frontends share one SRCU, so no callback may unregister
 * a frontend callback, its own or the other frontend's.
 */
static int (__rcu *hal_fe_cb[NRC_FRONTEND_MAX])(struct nrc_hal_event_data *ev);
static DEFINE_MUTEX(hal_callback_lock); /* serialises (un)registration */
DEFINE_STATIC_SRCU(hal_callback_srcu);
static bool hal_spi_registered;
/* frames dropped for want of a frontend (loading or on its way out) */
static atomic_long_t hal_fe_drops[NRC_FRONTEND_MAX];

/* Forward declarations */
static int
nrc_hal_spi_callback_handler(struct nrc_spi_event_data *backend_event);
static bool nrc_hal_handle_rx_data(struct nrc_spi_event_data *backend_event,
				   struct nrc_hal_event_data *hal_event);
static bool nrc_hal_handle_wim_data(struct nrc_spi_event_data *backend_event,
				    struct nrc_hal_event_data *hal_event);
static bool nrc_hal_process_wim_request(struct sk_buff *skb, struct hif *hif,
					struct wim *wim,
					struct nrc_hal_event_data *hal_event);
static bool nrc_hal_process_wim_event(struct nrc_hif_device *hdev,
				      struct sk_buff *skb, struct hif *hif,
				      struct wim *wim,
				      struct nrc_hal_event_data *hal_event);
static bool nrc_hal_handle_wdt_expired(struct nrc_spi_event_data *backend_event,
				       struct nrc_hal_event_data *hal_event);
static bool
nrc_hal_handle_fw_ready_from_wdt(struct nrc_spi_event_data *backend,
				 struct nrc_hal_event_data *hal_event);
static bool
nrc_hal_handle_request_fw_download(struct nrc_spi_event_data *backend_event,
				   struct nrc_hal_event_data *hal_event);
static bool
nrc_hal_handle_fw_ready_from_ps(struct nrc_spi_event_data *backend_event,
				struct nrc_hal_event_data *hal_event);
static bool
nrc_hal_handle_failed_to_enter_ps(struct nrc_spi_event_data *backend_event,
				  struct nrc_hal_event_data *hal_event);
static bool nrc_hal_handle_loopback(struct sk_buff *skb, struct hif *hif);
static void nrc_hal_handle_fw_lost(void);

/**
 * nrc_hal_forward_simple_event - Helper for simple event forwarding
 * @backend_event: Backend event data
 * @hal_event: HAL event to fill
 * @hal_type: HAL event type to set
 * @debug_name: Debug name for logging (can be NULL)
 *
 * Returns: true (always forward to frontend)
 */
static inline bool
nrc_hal_forward_simple_event(struct nrc_spi_event_data *backend_event,
			     struct nrc_hal_event_data *hal_event,
			     enum nrc_hal_event_type hal_type,
			     const char *debug_name)
{
	if (debug_name)
		DBG_STATE("Processing %s", debug_name);
	hal_event->type = hal_type;
	hal_event->data = backend_event->data;
	hal_event->data_len = backend_event->data_len;
	return true;
}

/**
 * nrc_hal_register_callback - Register frontend callback function
 * @type: Frontend type (WLAN, MCP)
 * @callback: Callback function to register
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_register_callback(enum nrc_frontend_type type,
			      nrc_hal_callback_fn callback)
{
	if (!callback) {
		ERR("Invalid callback function");
		return -EINVAL;
	}

	if (type >= NRC_FRONTEND_MAX) {
		ERR("Invalid frontend type %d", type);
		return -EINVAL;
	}

	mutex_lock(&hal_callback_lock);

	if (rcu_access_pointer(hal_fe_cb[type])) {
		mutex_unlock(&hal_callback_lock);
		ERR("HAL callback for frontend type %d already registered",
			type);
		return -EBUSY;
	}

	rcu_assign_pointer(hal_fe_cb[type], callback);

	mutex_unlock(&hal_callback_lock);

	DBG_HIF("Registered HAL callback for frontend type %d", type);
	return 0;
}
EXPORT_SYMBOL(nrc_hal_register_callback);

/**
 * nrc_hal_unregister_callback - Unregister frontend callback function
 * @type: Frontend type (WLAN, MCP)
 *
 * Waits for a dispatch still running the callback, so the caller (a frontend
 * on its way out) may free what it touches. Must not be called from the
 * callback itself.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_unregister_callback(enum nrc_frontend_type type)
{
	if (type >= NRC_FRONTEND_MAX) {
		ERR("Invalid frontend type %d", type);
		return -EINVAL;
	}

	mutex_lock(&hal_callback_lock);

	if (!rcu_access_pointer(hal_fe_cb[type])) {
		mutex_unlock(&hal_callback_lock);
		ERR("No HAL callback registered for frontend type %d",
			type);
		return -ENOENT;
	}

	RCU_INIT_POINTER(hal_fe_cb[type], NULL);

	mutex_unlock(&hal_callback_lock);

	synchronize_srcu(&hal_callback_srcu);

	DBG_HIF("Unregistered HAL callback for frontend type %d", type);
	return 0;
}
EXPORT_SYMBOL(nrc_hal_unregister_callback);

/**
 * nrc_hal_drop_event_skb - Free the skb an undeliverable event carries
 * @event: Event that found no frontend
 *
 * An RX frame, a forwarded WIM event and a sent frame to free each hand
 * their skb to the frontend that receives the event, and that frontend frees
 * it on every path. With no frontend registered (not loaded, or on its way
 * out) nobody else would, so the dispatcher drops it here.
 *
 * Returns: true if a frame was dropped (an event without one only informs)
 */
static bool nrc_hal_drop_event_skb(struct nrc_hal_event_data *event)
{
	struct sk_buff *skb = event->data;

	if (!skb)
		return false;

	switch (event->type) {
	case NRC_HAL_EVT_RX_READY:
	case NRC_HAL_EVT_WIM_EVENT:
		/* Forwarded with the HIF header in place (see
		 * nrc_hal_handle_rx_data/nrc_hal_handle_wim_data) */
		NRC_SKB_TRACK_FREE(nrc_hal_core_get_hdev(), skb,
				   ((struct hif *)skb->data)->type, true, false);
		break;
	case NRC_HAL_EVT_FREE_SKB:
		/* Already counted as freed by nrc_hif_free_skb() */
		dev_kfree_skb_any(skb);
		break;
	default:
		return false;
	}
	return true;
}

/**
 * nrc_hal_trigger_event - Trigger callback for specific frontend type
 * @event: Event data to pass to callback (must include frontend_type)
 *
 * Calls the callback for the specific frontend type indicated in the event.
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_trigger_event(struct nrc_hal_event_data *event)
{
	nrc_hal_callback_fn callback;
	long drops;
	int ret, idx, fe;

	if (!event) {
		ERR("Invalid HAL event data");
		return -EINVAL;
	}

	if (event->frontend_type >= NRC_FRONTEND_MAX) {
		ERR("Invalid frontend type %d in event",
			event->frontend_type);
		return -EINVAL;
	}

	idx = srcu_read_lock(&hal_callback_srcu);

	callback = srcu_dereference(hal_fe_cb[event->frontend_type],
				    &hal_callback_srcu);
	if (callback) {
		ret = callback(event);
		if (ret < 0)
			ERR("HAL callback for frontend %d returned error: %d",
			    event->frontend_type, ret);
	} else {
		if (nrc_hal_drop_event_skb(event)) {
			fe = event->frontend_type;
			drops = atomic_long_inc_return(&hal_fe_drops[fe]);
			WARN_HIF("frame dropped, no frontend: fe=%d evt=%d drops=%ld",
				 fe, event->type, drops);
		}
		ret = -ENOENT;
	}

	srcu_read_unlock(&hal_callback_srcu, idx);

	return ret;
}

/* The FW lost the MCP setup with its WDT reboot; MCP has to re-send it. */
static void nrc_hal_notify_mcp_fw_ready(void)
{
	struct nrc_hal_event_data ev = {
		.frontend_type = NRC_FRONTEND_MCP,
		.type = NRC_HAL_EVT_TARGET_NOTI_FW_READY_FROM_WDT,
	};

	nrc_hal_trigger_event(&ev);
}

/**
 * nrc_hal_spi_callback_handler - Handle SPI events and forward to WLAN
 * @backend_event: SPI event data
 *
 * Returns: 0 on success, negative error code on failure
 */
static int
nrc_hal_spi_callback_handler(struct nrc_spi_event_data *backend_event)
{
	struct nrc_hal_event_data hal_event = {.frontend_type =
						       NRC_FRONTEND_WLAN,
					       .type = 0,
					       .data = NULL,
					       .data_len = 0};
	bool should_forward_to_frontend = false;
	int ret = 0;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!backend_event) {
		ERR("Invalid SPI event data");
		return -EINVAL;
	}

	if (!hdev) {
		ERR("No hdev");
		return -EINVAL;
	}

	//DBG_MON("HAL received SPI event type %d", backend_event->type);

	switch (backend_event->type) {
	case NRC_BACKEND_EVT_IRQ:
		hal_event.type = NRC_HAL_EVT_SPI_IRQ;
		hal_event.data = backend_event->data;
		hal_event.data_len = backend_event->data_len;
		should_forward_to_frontend = true;
		break;
	case NRC_BACKEND_EVT_RX_READY:
		should_forward_to_frontend =
			nrc_hal_handle_rx_data(backend_event, &hal_event);
		break;
	case NRC_BACKEND_EVT_TX_COMPLETE:
		hal_event.type = NRC_HAL_EVT_TX_COMPLETE;
		should_forward_to_frontend = true;
		break;
	case NRC_BACKEND_EVT_ERROR:
		hal_event.type = NRC_HAL_EVT_ERROR;
		should_forward_to_frontend = true;
		break;
	case NRC_BACKEND_EVT_RESET_TX:
		if (hdev) {
			nrc_wim_reset_hif_tx(hdev);
		} else {
			ERR("Invalid hdev pointer in RESET_TX event");
		}
		should_forward_to_frontend = false;
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_WDT_EXPIRED:
		should_forward_to_frontend =
			nrc_hal_handle_wdt_expired(backend_event, &hal_event);
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_FW_READY_FROM_WDT:
		should_forward_to_frontend = nrc_hal_handle_fw_ready_from_wdt(
			backend_event, &hal_event);
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_W_DISABLE_ASSERTED:
		should_forward_to_frontend = nrc_hal_forward_simple_event(
			backend_event, &hal_event,
			NRC_HAL_EVT_TARGET_NOTI_W_DISABLE_ASSERTED,
			"TARGET_NOTI_W_DISABLE_ASSERTED");
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_REQUEST_FW_DOWNLOAD:
		should_forward_to_frontend = nrc_hal_handle_request_fw_download(
			backend_event, &hal_event);
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_FW_READY_FROM_PS:
		should_forward_to_frontend = nrc_hal_handle_fw_ready_from_ps(
			backend_event, &hal_event);
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_FAILED_TO_ENTER_PS:
		should_forward_to_frontend = nrc_hal_handle_failed_to_enter_ps(
			backend_event, &hal_event);
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_TWT_SERVICE:
		nrc_ps_twt_sp(nrc_hal_core_get_hdev(), true);
		should_forward_to_frontend = nrc_hal_forward_simple_event(
			backend_event, &hal_event,
			NRC_HAL_EVT_TARGET_NOTI_TWT_SERVICE,
			NULL); /* per SP: logged once by the frontend (Ps) */
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_TWT_QUIET:
		nrc_ps_twt_sp(nrc_hal_core_get_hdev(), false);
		should_forward_to_frontend = nrc_hal_forward_simple_event(
			backend_event, &hal_event,
			NRC_HAL_EVT_TARGET_NOTI_TWT_QUIET,
			NULL); /* per SP: logged once by the frontend (Ps) */
		break;

	case NRC_BACKEND_EVT_TARGET_NOTI_BEACON_UPDATED:
	case NRC_BACKEND_EVT_TARGET_NOTI_FW_ENTER_TO_PS:
	case NRC_BACKEND_EVT_TARGET_NOTI_PS_READY:
		/* These events are handled in Backend layer only */
		should_forward_to_frontend = false;
		break;

	case NRC_BACKEND_EVT_FW_LOST:
		/* Reported to frontends through the recovery trigger */
		nrc_hal_handle_fw_lost();
		should_forward_to_frontend = false;
		break;

	default:
		ERR("Unknown Backend event type %d", backend_event->type);
		return -EINVAL;
	}

	if (should_forward_to_frontend) {
		ret = nrc_hal_trigger_event(&hal_event);
		if (hal_event.type == NRC_HAL_EVT_TARGET_NOTI_FW_READY_FROM_WDT)
			nrc_hal_notify_mcp_fw_ready();
	}

	return ret;
}

/**
 * nrc_hal_callback_init - Initialize HAL callback system
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_callback_init(void)
{
	int ret;

	if (hal_spi_registered) {
		DBG_HIF("HAL callback already registered, cleaning up first");
		nrc_hal_callback_cleanup();
	}

	ret = nrc_spi_register_callback(nrc_hal_spi_callback_handler);
	if (ret) {
		DBG_HIF("Failed to register SPI callback: %d", ret);
		return ret;
	}

	hal_spi_registered = true;

	return 0;
}

/**
 * nrc_hal_callback_cleanup - Cleanup HAL callback system
 */
void nrc_hal_callback_cleanup(void)
{
	int i;

	if (hal_spi_registered) {
		nrc_spi_unregister_callback();
		hal_spi_registered = false;
	}

	/*
	 * Frontends unregister before the HAL goes; one still registered here
	 * is dropped, and a call of it still running is waited for.
	 */
	mutex_lock(&hal_callback_lock);
	for (i = 0; i < NRC_FRONTEND_MAX; i++)
		RCU_INIT_POINTER(hal_fe_cb[i], NULL);
	mutex_unlock(&hal_callback_lock);

	synchronize_srcu(&hal_callback_srcu);
}

/**
 * nrc_hal_handle_wdt_expired - Handle watchdog timer expired event
 * @backend_event: Backend event data
 * @hal_event: HAL event to be filled for forwarding
 *
 * Original driver behavior:
 * 1. If drv_state == PS: recover HSPI and disconnect
 * 2. Set drv_state = REBOOT
 * 3. Reset slot/credit (spi_config_fw equivalent)
 * 4. HIF cleanup, TX queue clean
 * 5. Wait for TARGET_NOTI_FW_READY_FROM_WDT
 *
 * Returns: true if event should be forwarded to frontend, false otherwise
 */
static bool nrc_hal_handle_wdt_expired(struct nrc_spi_event_data *backend_event,
				       struct nrc_hal_event_data *hal_event)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_FW("HAL: No hdev available for WDT_EXPIRED");
		return false;
	}

	WRN(">>> IRQ 0x7D: WDT EXPIRED >>>");
	nrc_trx_stats_fw_wdt(); /* the health channel reports the count */

	/*
	 * If in PS state, need to recover HSPI first.
	 * Original driver calls nrc_hif_resume() and ieee80211_connection_loss()
	 * but we handle this through frontend callback.
	 */
	if (NRC_DRV_IS_ASLEEP(hdev)) {
		WRN("WDT during PS - will notify frontend for recovery");
	}

	/* Set driver state to REBOOT to indicate WDT recovery in progress */
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_REBOOT);

	/* Reset slot/credit - equivalent to spi_config_fw() in original driver */
	nrc_hif_reset_slot_credit();

	/* Clean up all pending WIM responses from before WDT reset */
	nrc_wim_cleanup_pending_responses(hdev);

	/*
	 * Forward to frontend for connection_loss handling if needed.
	 * Frontend will call ieee80211_connection_loss() for STA mode.
	 */
	hal_event->type = NRC_HAL_EVT_TARGET_NOTI_WDT_EXPIRED;
	hal_event->data = backend_event->data;
	hal_event->data_len = backend_event->data_len;
	return true;
}

/**
 * nrc_hal_handle_fw_lost - Backend found no FW running on the chip
 *
 * The chip lost its FW without a WDT notification. Clear fw.loaded so TX and
 * WIM stop talking to the chip, release the WIM waiters and report it with
 * the recovery trigger (recoveryd, if running, restarts the driver). The
 * core does not reload the FW itself.
 *
 * Taken only in RUNNING and not during a FW download: during a chip WDT
 * (REBOOT) or a download (LOADING) the FW is expected to be absent for a
 * while. fw.loaded is cleared first and the chip checked again afterwards,
 * so a download that finishes meanwhile (0xDC reload in the IRQ thread) is
 * not overridden. Reports are serialized whatever thread they come from.
 */
static void nrc_hal_handle_fw_lost(void)
{
	static DEFINE_MUTEX(fw_lost_lock);
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev)
		return;

	mutex_lock(&fw_lost_lock);

	if (!READ_ONCE(hdev->fw.loaded) || !NRC_DRV_IS_RUNNING(hdev) ||
	    atomic_read(&hdev->fw.state) == NRC_FW_LOADING)
		goto out;

	WRITE_ONCE(hdev->fw.loaded, false);
	if (atomic_read(&hdev->fw.state) == NRC_FW_LOADING ||
	    nrc_hif_ops_fw_is_loaded()) {
		/* FW is being downloaded or is running again */
		WRITE_ONCE(hdev->fw.loaded, true);
		goto out;
	}

	ERR_FW("HAL: FW lost on the chip (drv=%s), stop FW communication",
	       NRC_DRV_STATE_STR(hdev));
	nrc_wim_cleanup_pending_responses(hdev);
	nrc_recovery_start(hdev, "fw_lost");
out:
	mutex_unlock(&fw_lost_lock);
}

/**
 * nrc_hal_handle_fw_ready_from_wdt - Handle firmware ready from WDT reset event
 * @backend_event: Backend event data
 * @hal_event: HAL event to be filled for forwarding
 *
 * Original driver behavior:
 * 1. Set PS state to WAKE
 * 2. HIF resume
 * 3. nrc_mac_restart -> ieee80211_restart_hw
 * 4. Set drv_state = RUNNING
 *
 * Returns: true if event should be forwarded to frontend, false otherwise
 */
static bool
nrc_hal_handle_fw_ready_from_wdt(struct nrc_spi_event_data *backend_event,
				 struct nrc_hal_event_data *hal_event)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_FW("HAL: No hdev available for FW_READY_FROM_WDT");
		return false;
	}

	INFO(">>> IRQ 0x9D: FW READY FROM WDT >>>");

	/* Update PS state to WAKE - FW is now running */
	nrc_ps_handle_fw_ready();

	/* Reset slot/credit again to ensure clean state */
	nrc_hif_reset_slot_credit();

	/* FW reported ready: it is on the chip again (see nrc_fw.loaded) */
	WRITE_ONCE(hdev->fw.loaded, true);

	/* Set driver state to RUNNING - WDT recovery complete */
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_RUNNING);

	/*
	 * Notify frontends that FW is ready after WDT.
	 * Frontend will call ieee80211_restart_hw() to restart mac80211.
	 */
	hal_event->type = NRC_HAL_EVT_TARGET_NOTI_FW_READY_FROM_WDT;
	hal_event->data = backend_event->data;
	hal_event->data_len = backend_event->data_len;
	return true;
}

/**
 * nrc_hal_handle_request_fw_download - Handle firmware download request event
 * @backend_event: Backend event data
 * @hal_event: HAL event to be filled for forwarding
 *
 * Returns: true if event should be forwarded to frontend, false otherwise
 */
static bool
nrc_hal_handle_request_fw_download(struct nrc_spi_event_data *backend_event,
				   struct nrc_hal_event_data *hal_event)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_ps_event_data wake_event;

	if (!hdev) {
		ERR("Invalid HIF device for FW download request");
		return false;
	}

	/* Check if module is unloading */
	if (NRC_DRV_IS_STOPPED(hdev)) {
		DBG_PS("Module unloading, skip FW download");
		return false;
	}

	/* Check if FW structure is valid - critical for cleanup race condition
	 * If fw.priv is NULL, it means HAL cleanup has already freed FW resources */
	if (!hdev->fw.priv) {
		DBG_PS("FW structure not initialized, skip FW download (cleanup in progress?)");
		return false;
	}

	/* Skip if FW is already loading or active (duplicate event) */
	if (atomic_read(&hdev->fw.state) == NRC_FW_LOADING) {
		WARN_PS("FW download already in progress, ignoring duplicate request");
		return false;
	}

	/* SPI module already logged 0xDC IRQ reception */

	/* Check if this is passive wake (SLEEP state) - just transition to WAKING */
	if (NRC_PS_IS_ASLEEP(hdev)) {
		/* Transition to WAKING state - FW_READY interrupt will complete the wake */
		wake_event.event = NRC_PS_EVT_WAKE_REQ;
		wake_event.mode = NRC_PS_NONE;
		wake_event.reason = NRC_PS_REASON_TARGET_FW_READY;
		nrc_ps_handle_event(hdev, &wake_event);
	}

	/* The download alone takes ~1.2 s: keep the wake watchdog off it */
	nrc_ps_wake_wd_kick(hdev, false);

	/* nrc_fw_reload handles FW loading for PS wake scenarios */
	if (nrc_fw_reload(hdev) != 0) {
		/*
		 * FW download aborted (no ACK from the ROM, file missing).
		 * The device sent 0xDC but FW never booted, so 0xEC will not arrive.
		 * Without 0xEC, nrc_ps_handle_fw_ready() is never called, leaving
		 * the PS state machine stuck in WAKING and the PS dynamic timer
		 * never restarted — causing the "RX wakeup / timer stops" symptom.
		 *
		 * Recover by putting the PS state back to SLEEP and releasing the
		 * wake line so the next request can retry.
		 */
		struct nrc_ps_event_data fail_event = {
			.event = NRC_PS_EVT_TIMEOUT,
			.mode  = NRC_PS_NONE,
		};
		ERR_PS("FW reload failed after 0xDC wake — PS state recovery");
		if (nrc_ps_handle_event(hdev, &fail_event) == -ETIMEDOUT)
			nrc_ps_wake_gpio_release(hdev);
	} else {
		/* Image handed over: 0xEC (or 0x9D) must follow */
		nrc_ps_wake_wd_kick(hdev, true);
	}

	/* This event is handled in HAL, no need to forward */
	return false;
}

/**
 * nrc_hal_handle_fw_ready_from_ps - Handle firmware ready from power save event
 * @backend_event: Backend event data
 * @hal_event: HAL event to be filled for forwarding
 *
 * Returns: true if event should be forwarded to frontend, false otherwise
 */
static bool
nrc_hal_handle_fw_ready_from_ps(struct nrc_spi_event_data *backend_event,
				struct nrc_hal_event_data *hal_event)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_PS("HAL: No hdev available for FW_READY_FROM_PS");
		return false;
	}

	/* SPI module already logged 0xEC/0x11 IRQ reception */

	/* HAL handles HIF-level operations */
	if (hdev->params->fw_name == NULL) {
		/* It's for CSPI RAM Mode (no FW download) */
		nrc_hif_reset_slot_credit();
	}

	/* Signal wake completion - this updates PS state machine via event */
	nrc_ps_handle_fw_ready();

	/* Notify frontends that wakeup is complete */
	hal_event->type = NRC_HAL_EVT_WAKE_DONE;
	hal_event->data = NULL;
	hal_event->data_len = 0;
	return true;
}

/**
 * nrc_hal_handle_failed_to_enter_ps - Handle failed to enter power save event
 * @backend_event: Backend event data
 * @hal_event: HAL event to be filled for forwarding
 *
 * HAL processes PS recovery operations (resume HIF, update state machine),
 * then notifies frontends for WLAN-specific actions (beacon monitoring, etc.)
 *
 * Returns: true if event should be forwarded to frontend, false otherwise
 */
static bool
nrc_hal_handle_failed_to_enter_ps(struct nrc_spi_event_data *backend_event,
				  struct nrc_hal_event_data *hal_event)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_ps_event_data event_data = {
		.event = NRC_PS_EVT_WAKE_REQ,
		.mode = NRC_PS_NONE,
		.timeout_ms = 0,
		.reason = NRC_PS_REASON_TARGET_FAILED_ENTER_PS,
	};

	if (!hdev) {
		ERR_PS("HAL: No hdev for FAILED_TO_ENTER_PS");
		return false;
	}

	WARN_PS("HAL: FW failed to enter PS - recovering");

	/* HAL handles HIF resume */
	nrc_hif_ops_rx_thread_resume();

	/* Update PS state machine via event */
	nrc_ps_handle_event(hdev, &event_data);

	DBG_PS("HAL: PS recovery complete, notifying frontends");

	/* Notify frontends for WLAN-specific actions */
	hal_event->type = NRC_HAL_EVT_PS_ENTER_FAILED;
	hal_event->data = NULL;
	hal_event->data_len = 0;
	return true;
}

/*
 * Hand a firmware core dump to devcoredump: it appears as
 * /sys/class/devcoredump/devcdN/data, readable by root only, until userspace
 * reads and releases it or the devcoredump timeout drops it. The buffer
 * belongs to devcoredump from the call on, whatever happens to the dump;
 * a dump arriving while this device's previous one is still held is
 * discarded there. Runs in the RX thread, so it may sleep.
 */
static void nrc_hal_fw_coredump(struct nrc_hif_device *hdev, const void *data,
				size_t len)
{
	void *buf;

	if (!hdev || !hdev->dev || !len)
		return;

	/* without it devcoredump drops every dump unseen: say so, once */
	if (!IS_ENABLED(CONFIG_DEV_COREDUMP)) {
		dev_warn_once(hdev->dev,
			      "firmware core dumps are discarded: kernel built without CONFIG_DEV_COREDUMP\n");
		return;
	}

	buf = vmalloc(len);	/* a failure is already reported by vmalloc */
	if (!buf)
		return;
	memcpy(buf, data, len);
	dev_coredumpv(hdev->dev, buf, len, GFP_KERNEL);
	INFO_FW("core dump to devcoredump: len=%zu", len);
}

/**
 * nrc_hal_handle_rx_data - Handle RX data with intelligent routing based on HIF packet type
 * @backend_event: Backend event data containing the received packet
 * @hal_event: HAL event to be filled for forwarding to WLAN
 *
 * Analyzes incoming RX data packet types and determines intelligent routing:
 * - HIF_TYPE_FRAME: Always forward to WLAN (802.11 frames)
 * - HIF_TYPE_WIM: Forward to WLAN for WIM processing
 * - HIF_TYPE_LOG: Forward to WLAN for netlink interface
 * - HIF_TYPE_DUMP: Process in HAL, firmware core dump to devcoredump
 * - HIF_TYPE_LOOPBACK: Process in HAL for debug testing (DEBUG builds only)
 * - Other types: Forward to WLAN for appropriate handling
 *
 * Returns: true if packet should be forwarded to WLAN, false if handled in HAL
 */
static bool nrc_hal_handle_rx_data(struct nrc_spi_event_data *backend_event,
				   struct nrc_hal_event_data *hal_event)
{
	struct sk_buff *skb;
	struct hif *hif;
	struct nrc_hif_device *hdev;

	if (!backend_event || !backend_event->data || !hal_event) {
		ERR("Invalid parameters for RX data handling");
		return false;
	}

	skb = (struct sk_buff *)backend_event->data;
	hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		NRC_SKB_TRACK_FREE(NULL, skb, HIF_TYPE_FRAME, true, false);
		return false;
	}

	/* A frame that cannot be routed is dropped here. It used to go on as
	 * an RX_READY event without its skb, which every frontend refused, so
	 * nobody ever freed it. */
	if (skb->len < sizeof(struct hif)) {
		NRC_HIF_STAT_ERR(hdev, rx_len_err,
				 "HIF RX too short: %u bytes, dropped",
				 skb->len);
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_FRAME, true, false);
		return false;
	}

	hif = (struct hif *)skb->data;
	// DBG_RX("HAL RX: Analyzing packet type=%u subtype=%u len=%u skb_len=%u",
	// 	hif->type, hif->subtype, hif->len, skb->len);

	if (skb->len != hif->len + sizeof(*hif)) {
		NRC_HIF_STAT_ERR(hdev, rx_len_err,
				 "HIF length mismatch: skb %u hif %u, dropped",
				 skb->len, hif->len);
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return false;
	}

	/* Set basic HAL event properties */
	hal_event->type = NRC_HAL_EVT_RX_READY;
	hal_event->data = skb;
	hal_event->data_len = skb->len;

	/* Track FRAME SKB queued for frontend processing (RX path) */
	NRC_SKB_TRACK_QUEUE(hdev, skb, hif->type, true);

	/* FW is alive - stamp the passive liveness evidence and kick WDT */
	nrc_trx_stats_hif_rx();
	nrc_recovery_wdt_kick(hdev);

	/* Route based on HIF packet type - following original hif_receive_skb logic */
	switch (hif->type) {
	case HIF_TYPE_FRAME:
		/*
		 * MCP or WLAN? The firmware writes subtype and checksum only into
		 * the MCP frames it classifies (callback_from_downlink). In every
		 * other received frame bytes 1-3 of the HIF header still hold the
		 * first PHY SIG word; on a 1 MHz channel that is MCS[3:1],
		 * aggregation and length, so a non-aggregated PSDU of 2 (mod 16)
		 * bytes sent at MCS 0-3 reads as subtype 32/33. Such a frame is
		 * not MCP (it used to be dropped here as a "checksum mismatch").
		 * Only a matching checksum makes a frame MCP; the rest go to WLAN.
		 */
		if (hif->subtype == HIF_FRAME_SUB_MCP_PROTOCOL ||
		    hif->subtype == HIF_FRAME_SUB_MCP_DATA) {
			u8 expected_checksum =
				HIF_HEADER_CALC_CHECKSUM(hif->type, hif->len);
			if (hif->flags == expected_checksum) {
				hal_event->frontend_type = NRC_FRONTEND_MCP;
				return true;
			}
			atomic_inc(&hdev->stats.rx_sig_subtype); /* hif_stats */
			DBG_HIF("rx sig subtype to wlan: subtype=%u flags=0x%02x len=%d n=%d",
				hif->subtype, hif->flags, hif->len,
				atomic_read(&hdev->stats.rx_sig_subtype));
			hif->subtype = HIF_FRAME_SUB_DATA_BE;
			hif->flags = 0;
		}

		/* All other 802.11 frames (data, management, control) go to WLAN */
		return true;

	case HIF_TYPE_WIM:
		/* WIM (Wireless Interface Module) packets - process in HAL first */
		return nrc_hal_handle_wim_data(backend_event, hal_event);

	case HIF_TYPE_LOG:
		/* Log packets go to WLAN for netlink interface via nrc_netlink_rx() */
		return true;

	case HIF_TYPE_DUMP:
		/* Pull HIF header before processing dump data */
		skb_pull(skb, sizeof(*hif));
		nrc_hal_fw_coredump(hdev, skb->data, hif->len);
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return false; /* Processed in HAL, don't forward to WLAN */

	case HIF_TYPE_LOOPBACK:
		return nrc_hal_handle_loopback(skb, hif);

	case HIF_TYPE_NANOPB:
	case HIF_TYPE_UART_CMD:
	case HIF_TYPE_SSP_READYRX:
	case HIF_TYPE_SSP_PING:
	case HIF_TYPE_SSP_PONG:
	case HIF_TYPE_SSP_SKIP:
		// DBG_HIF("HIF packet type %u - forwarding to WLAN", hif->type);
		return true;

	default:
		ERR("Unknown HIF packet type %u - freeing packet",
			hif->type);
		print_hex_dump(KERN_DEBUG, "hif type err ", DUMP_PREFIX_NONE,
			       16, 1, skb->data, skb->len > 32 ? 32 : skb->len,
			       false);
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return false; /* Packet freed in HAL, don't forward to WLAN */
	}
}

/**
 * nrc_hal_handle_wim_data - Handle WIM packet processing in HAL
 * @backend_event: Original SPI event
 * @hal_event: HAL event to be configured for WLAN forwarding
 *
 * Process WIM packets in HAL first. HAL-only WIM commands are handled completely here.
 * WIM commands with WLAN dependencies are forwarded to WLAN via callback chain.
 *
 * Returns: true to forward to WLAN, false if processed completely in HAL
 */
static bool nrc_hal_handle_wim_data(struct nrc_spi_event_data *backend_event,
				    struct nrc_hal_event_data *hal_event)
{
	struct sk_buff *skb = (struct sk_buff *)backend_event->data;
	struct hif *hif = (struct hif *)skb->data;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	enum nrc_hal_event_type wim_event_type;
	struct wim *wim;

	/*
	 * The reads below (hif->type, then the WIM header) need a full HIF
	 * header plus a full WIM header. hif->type is not yet validated here,
	 * and hdev may be NULL.
	 */
	if (skb->len < sizeof(*hif) + sizeof(struct wim)) {
		NRC_HAL_DROP_INC(wim_trunc);
		pr_err_ratelimited("nrc: drop truncated WIM (len=%u)\n",
				   skb->len);
		NRC_SKB_TRACK_FREE(hdev, skb, HIF_TYPE_WIM, true, false);
		return false;
	}

	if (!hdev) {
		ERR("%s: No HIF device available, dropping WIM packet",
			__func__);
		/* Error drop: no hdev available, use hif type from header */
		NRC_SKB_TRACK_FREE(NULL, skb, hif->type, true, false);
		return false;
	}

	if (NRC_HIF_DRV_STATE(hdev) < NRC_DRV_START) {
		ERR("%s: DRV(%s) not START, dropping WIM packet", __func__,
			NRC_DRV_STATE_STR(hdev));
		/* Error drop: driver not ready, use hif type from header */
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return false;
	}

	/* Remove HIF header */
	skb_pull(skb, sizeof(*hif));

	wim = (struct wim *)skb->data;

	/* Determine WIM subtype and handle appropriately */
	switch (hif->subtype) {
	case HIF_WIM_SUB_REQUEST:
		nrc_hal_process_wim_request(skb, hif, wim, hal_event);
		/* Track WIM request free with parsed cmd/event */
		NRC_SKB_TRACK_WIM_FREE(hdev, skb, wim->cmd, wim->event, true,
				       false);
		return false;

	case HIF_WIM_SUB_RESPONSE:
		/* WIM RESPONSE is always handled in HAL, never forwarded to frontend
		 * If handler stored SKB (return 1), we don't free it here.
		 * If handler didn't store SKB (return 0 or error), we free it here.
		 */
		if (nrc_wim_response_handler(skb) != 1) {
			/* SKB not stored, free it */
			NRC_SKB_TRACK_WIM_FREE(hdev, skb, wim->cmd, wim->event,
					       true, false);
		}
		return false;

	case HIF_WIM_SUB_EVENT:
		if (nrc_hal_process_wim_event(hdev, skb, hif, wim, hal_event)) {
			/* Track WIM event free with parsed cmd/event */
			NRC_SKB_TRACK_WIM_FREE(hdev, skb, wim->cmd, wim->event,
					       true, false);
			return false;
		}
		wim_event_type = NRC_HAL_EVT_WIM_EVENT;
		break;

	default:
		ERR_WIM("%s: Unknown HIF subtype %u, dropping packet", __func__,
			hif->subtype);
		/* Error drop: unknown WIM subtype, use hif type */
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
		return false;
	}

	/* Restore HIF header */
	skb_push(skb, sizeof(*hif));

	/* Configure HAL event for frontend forwarding */
	hal_event->type = wim_event_type;
	hal_event->data = skb;
	hal_event->data_len = skb->len;

	return true; /* Forward to appropriate frontend */
}

/**
 * nrc_hal_process_wim_request - Process WIM request in HAL if possible
 * @skb: SKB with HIF header removed
 * @hif: HIF header info
 * @wim: WIM header info
 * @hal_event: HAL event structure to configure frontend routing
 *
 * Process WIM requests that can be handled entirely in HAL without WLAN dependencies.
 *
 * Architecture Design:
 * - WIM_CMD_FW_RELOAD: Requires WLAN layer processing (firmware management, device restart)
 * - Other WIM commands: Most need WLAN processing for IEEE80211 dependencies
 *
 * Returns: true if processed in HAL (packet consumed), false if needs WLAN processing
 */
static bool nrc_hal_process_wim_request(struct sk_buff *skb, struct hif *hif,
					struct wim *wim,
					struct nrc_hal_event_data *hal_event)
{
	bool consumed = false;

	DBG_WIM("Processing request cmd %d(%s)", wim->cmd,
		nrc_wim_cmd_str(wim->cmd));

	switch (wim->cmd) {
	case WIM_CMD_FW_RELOAD:
		nrc_wim_handle_fw_reload();
		consumed = true;
		break;
	default:
		ERR("%s: WIM request cmd 0x%x forwarding to frontend",
			__func__, wim->cmd);
		consumed = false; /* Forward unknown requests to frontend */
		break;
	}

	return consumed;
}

/**
 * nrc_hal_handle_rf_cal_status - Log the result of the RF calibration page selection
 * @skb: SKB with HIF header removed
 * @wim: WIM header info
 *
 * WIM_EVENT_RF_CAL_STATUS: the target selected, or failed to select, an RF
 * calibration page for the country code. Without a usable page the target
 * forces TX gain 0 (no RF output), so the failure is reported as an error.
 */
static void nrc_hal_handle_rf_cal_status(struct sk_buff *skb, struct wim *wim)
{
	struct wim_tlv *tlv;
	struct wim_rf_cal_status_param *st;

	if (wim->n_tlvs < 1 ||
	    skb->len < sizeof(*wim) + sizeof(struct wim_tlv) + sizeof(*st))
		return;

	tlv = (struct wim_tlv *)wim->payload;
	if (tlv->t != WIM_TLV_RF_CAL_STATUS || tlv->l < sizeof(*st))
		return;

	st = (struct wim_rf_cal_status_param *)tlv->v;
	if (st->selected)
		INFO("RF calibration page selected for %c%c/%u",
		     st->country_code[0], st->country_code[1], st->id);
	else
		ERR("No suitable RF calibration page selected for %c%c/%u (TX gain forced to 0: no RF output)",
		    st->country_code[0], st->country_code[1], st->id);
}

/**
 * nrc_hal_process_wim_event - Process WIM event in HAL if possible
 * @hdev: HIF device
 * @skb: SKB with HIF header removed
 * @hif: HIF header info
 * @wim: WIM header info
 * @hal_event: HAL event structure to configure frontend routing
 *
 * Process WIM events based on their type. HAL handles hardware/system level events,
 * while IEEE80211/MAC related events are forwarded to WLAN.
 *
 * Architecture Design:
 * HAL Processing:
 * - WIM_EVENT_CREDIT_REPORT: TX credit management
 * - WIM_EVENT_PS_*: Power save state management
 * - WIM_EVENT_KEEP_ALIVE: System keep-alive
 * - WIM_EVENT_LBT_*: Listen Before Talk events
 * - WIM_EVENT_READY: Firmware ready state
 * - WIM_EVENT_RF_CAL_STATUS: RF calibration page selection result (log only)
 *
 * WLAN Processing:
 * - WIM_EVENT_SCAN_COMPLETED: IEEE80211 scan management
 * - WIM_EVENT_REQ_DEAUTH: IEEE80211 deauth handling
 * - WIM_EVENT_CSA/CH_SWITCH: IEEE80211 channel switching
 * - WIN_EVENT_CLEAN_TXQ_STA: IEEE80211 TX queue management
 *
 * Returns: true if processed in HAL (packet consumed), false if needs WLAN processing
 */
static bool nrc_hal_process_wim_event(struct nrc_hif_device *hdev,
				      struct sk_buff *skb, struct hif *hif,
				      struct wim *wim,
				      struct nrc_hal_event_data *hal_event)
{
	bool consumed = false;
	u8 expected_checksum = 0;

	/* Use CREDIT mask for CREDIT_REPORT events, WIM mask for others */
	/* Note: For CREDIT_REPORT, logging is done in nrc_wim_update_tx_credit only when values change */
	if (wim->event != WIM_EVENT_CREDIT_REPORT) {
		DBG_WIM("Processing event %d(%s)", wim->event,
			nrc_wim_event_str(wim->event));
	}

	switch (wim->event) {
	case WIM_EVENT_READY:
		nrc_wim_handle_fw_ready(hdev);
		consumed = true;
		break;

	case WIM_EVENT_CREDIT_REPORT:
		nrc_wim_update_tx_credit(hdev, wim, skb->len);
		consumed = true;
		break;

	case WIM_EVENT_PS_READY:
		consumed = true;
		break;

	case WIM_EVENT_PS_WAKEUP:
		consumed = true;
		break;

	case WIM_EVENT_KEEP_ALIVE:
		complete(&hdev->keep_alive);
		consumed = true;
		break;

	case WIM_EVENT_LBT_ENABLED:
		consumed = true;
		break;

	case WIM_EVENT_LBT_DISABLED:
		consumed = true;
		break;

	case WIM_EVENT_SCAN_COMPLETED:
		consumed = false;
		break;

	case WIM_EVENT_REQ_DEAUTH:
		consumed = false;
		break;

	case WIM_EVENT_CSA:
		consumed = false;
		break;

	case WIM_EVENT_CH_SWITCH:
		consumed = false;
		break;

	case WIN_EVENT_CLEAN_TXQ_STA:
		consumed = false;
		break;

	case WIM_EVENT_DCS_SWITCH_REQ:
	case WIM_EVENT_CHMGR_RELAY:
		/* channel manager events: the WLAN frontend relays them to chmgrd */
		consumed = false;
		break;

	case WIM_EVENT_REQ_DEAUTH_BY_FORCE:
		/* FW detected abnormal TSF and requests forced disconnection.
		 * Forward to WLAN frontend which calls ieee80211_connection_loss().
		 */
		consumed = false;
		break;

	case WIM_EVENT_RF_CAL_STATUS:
		nrc_hal_handle_rf_cal_status(skb, wim);
		consumed = true;
		break;

	/* MCP-specific events - forward to MCP frontend */
	case WIM_EVENT_MCP_NEXT_GROUP:
	case WIM_EVENT_MCP_KEEP_ALIVE:
	case WIM_EVENT_MCP_SCHEDULE_REPORT:
	case WIM_EVENT_MCP_IMMEDIATE_REPORT:
	case WIM_EVENT_MCP_SLOT_PRESENCE:
	case WIM_EVENT_MCP_CHANNEL_CHANGED:
		expected_checksum =
			HIF_HEADER_CALC_CHECKSUM(hif->type, hif->len);
		if (hif->flags != expected_checksum) {
			ERR_HIF("MCP wim checksum mismatch: flags=0x%02x, expected=0x%02x type:%d len:%d event:%d",
				hif->flags, expected_checksum, hif->type,
				hif->len, wim->event);
			return true;
		}
		if (hal_event)
			hal_event->frontend_type = NRC_FRONTEND_MCP;
		consumed = false; /* Forward to MCP frontend */
		break;

	default:
		ERR("%s: Unknown WIM event 0x%x, forwarding to WLAN",
			__func__, wim->event);
		consumed = false; /* Forward unknown events to WLAN */
		break;
	}

	return consumed;
}

/**
 * nrc_hal_handle_loopback - Handle HIF_TYPE_LOOPBACK packets
 * @skb: SKB containing loopback data
 * @hif: HIF header info
 *
 * Process loopback test packets for performance measurement and debug testing.
 * This function handles timing measurements and test completion detection.
 *
 * Returns: false (processed completely in HAL, don't forward to WLAN)
 */
static bool nrc_hal_handle_loopback(struct sk_buff *skb, struct hif *hif)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	struct nrc_debug *debug;
	struct hif_lb_hdr *hif_new;
	u8 *str[] = {"LOOPBACK ", "", "DATA "};
	u32 *d;

	if (!hdev || !hdev->debug) {
		DBG_HIF("No HIF device or debug structure for loopback processing");
		/* Error drop: no hdev, use hif type */
		NRC_SKB_TRACK_FREE(NULL, skb, hif->type, true, false);
		return false;
	}

	debug = hdev->debug;

	/* Pull HIF header for loopback processing */
	skb_pull(skb, sizeof(*hif));

	/* Original loopback RX processing from hif_receive_skb */
	hif_new = (struct hif_lb_hdr *)(skb->data - sizeof(struct hif));

	debug->rcv_time_last = ktime_to_us(ktime_get());
	/* hif_new->index is echoed back by the chip, so it must be bounded
	 * against the array the host actually allocated (time_info_count)
	 * before it is used to index time_info_array. */
	if (hif_new->subtype == LOOPBACK_MODE_RX_ONLY) {
		if (debug->time_info_array &&
		    hif_new->index < debug->time_info_count) {
			(debug->time_info_array + hif_new->index)->_i =
				hif_new->index;
		}
	}
	if (hif_new->subtype != LOOPBACK_MODE_TX_ONLY) {
		if (debug->time_info_array &&
		    hif_new->index < debug->time_info_count) {
			(debug->time_info_array + hif_new->index)->_rxt =
				debug->rcv_time_last;
		}
	}
	if (hif_new->index == 0) {
		debug->rcv_time_first = debug->rcv_time_last;
		INFO("[Loopback Test] First frame received time: %llu",
		     debug->rcv_time_first);
	}

	if (hif_new->subtype == LOOPBACK_MODE_TX_ONLY) {
		d = (u32 *)(skb->data);
		debug->arv_time_first = *d;
		debug->arv_time_last = *(d + 2);
		INFO("[Loopback Test][TX only] -- test done --");
	} else {
		if (hif_new->index > hif_new->count - 4) {
			if (debug->lb_hexdump) {
				print_hex_dump(KERN_DEBUG, "HIF ",
					       DUMP_PREFIX_NONE, 16, 1,
					       skb->data - sizeof(struct hif),
					       8, false);
				print_hex_dump(KERN_DEBUG,
					       str[hif_new->subtype],
					       DUMP_PREFIX_NONE, 16, 1,
					       skb->data, skb->len, false);
			}
			d = (u32 *)(skb->data);
			debug->arv_time_first = *d;
			debug->arv_time_last = *(d + 2);
		}
		if (hif_new->index == hif_new->count - 1) {
			INFO("[Loopback Test] Last frame received time: %llu",
			     debug->rcv_time_last);
			if (hif_new->subtype == LOOPBACK_MODE_ROUNDTRIP) {
				INFO("[Loopback Test][Round-trip] -- test done --");
			} else if (hif_new->subtype == LOOPBACK_MODE_RX_ONLY) {
				INFO("[Loopback Test][RX only] -- test done --");
			}
		}
	}

	NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
	return false; /* Processed completely in HAL, don't forward to WLAN */
}
