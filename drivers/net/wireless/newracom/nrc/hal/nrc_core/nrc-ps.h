/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * NRC Power Save Module Header
 *
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

#ifndef _NRC_PS_H_
#define _NRC_PS_H_

#include "nrc-ps-common.h"

/* Target sleep/wake timing constants */
#define TARGET_MAX_TIME_TO_FALL_ASLEEP 550 /* ms */

/* Forward declarations */
struct nrc_hif_device;
struct work_struct;

/* State Machine API - Single entry point for all PS state transitions */

/* nrc_ps_handle_event(): a wake request held until the sleep entry ends */
#define NRC_PS_WAKE_DEFERRED 2

/**
 * nrc_ps_handle_event - Handle PS state machine event
 * @hdev: HIF device structure
 * @event_data: Event data with type, mode, timeout, reason
 *
 * This is the SINGLE entry point for all PS state transitions.
 * All state changes must go through this function to maintain consistency.
 *
 * Returns: 0 on success, 1 if already in the requested state,
 * NRC_PS_WAKE_DEFERRED for a wake request held until the sleep entry ends,
 * negative error code on failure
 */
int nrc_ps_handle_event(struct nrc_hif_device *hdev,
			struct nrc_ps_event_data *event_data);

/**
 * nrc_ps_request_wake - Request wake from atomic context (TX tasklet)
 * @hdev: HIF device structure
 * @reason: Reason for wake request
 *
 * Safe to call from atomic context. Raises the wakeup GPIO at once, except
 * during a sleep entry (SLEEPING): the wake is held until the entry ends.
 *
 * Returns: 0 if wake initiated or deferred until the sleep entry ends,
 * 1 if already awake, negative on error
 */
int nrc_ps_request_wake(struct nrc_hif_device *hdev, enum NRC_PS_REASON reason);

/**
 * nrc_ps_request_wake_sync - Synchronous wake with timeout
 * @hdev: HIF device structure
 * @timeout_ms: Timeout in milliseconds (0 for async)
 * @reason: Reason for wake request
 *
 * Must be called from sleepable context. Waits for FW_READY.
 *
 * Returns: 0 on success, negative on timeout/error
 */
int nrc_ps_request_wake_sync(struct nrc_hif_device *hdev, int timeout_ms,
			     enum NRC_PS_REASON reason);

/* PS Interrupt Handler */
void nrc_ps_handle_fw_ready(void);

/* Wake watchdog and host wake line (see "Wake Watchdog" in nrc-ps.c) */
void nrc_ps_wake_gpio_release(struct nrc_hif_device *hdev);
void nrc_ps_wake_wd_kick(struct nrc_hif_device *hdev, bool reloaded);
void nrc_ps_wake_wd_cancel_sync(void);

/* HAL Master PS Operations */

/**
 * nrc_hal_ps_request_sleep - Request sleep mode (HAL Master)
 * @mode: Power save mode
 * @timeout: Sleep duration in ms
 * @wowlan: WoWLAN configuration (optional)
 * @reason: Reason for PS mode change
 *
 * Handles complete sleep sequence including state machine and HW operations.
 * Returns: 0 on success, negative on failure
 */
int nrc_hal_ps_request_sleep(enum NRC_PS_MODE mode, u64 timeout,
			     struct cfg80211_wowlan *wowlan,
			     enum NRC_PS_REASON reason);

/**
 * nrc_hal_ps_request_wake - Request wake from sleep (HAL Master)
 * @timeout_ms: Timeout in ms (0 for async)
 * @reason: Reason for wake
 *
 * Handles complete wake sequence including state machine and HW operations.
 * Returns: 0 on success, negative on failure
 */
int nrc_hal_ps_request_wake(int timeout_ms, enum NRC_PS_REASON reason);

/* STA TWT session: SP-scheduled Non-TIM sleep */
void nrc_ps_twt_init(struct nrc_hif_device *hdev);
void nrc_ps_twt_deinit(struct nrc_hif_device *hdev);
void nrc_ps_twt_sp(struct nrc_hif_device *hdev, bool start);
void nrc_hal_ps_twt_enable(bool enable);

/* Frontend PS ops (nrc_hal_ops) */
int nrc_hal_ps_request_tx_wake(bool mgmt);
bool nrc_hal_ps_sleep_allowed(void);
int nrc_hal_ps_hold_awake(int timeout_ms, enum NRC_PS_REASON reason);
void nrc_hal_ps_release_awake(void);

#endif /* _NRC_PS_H_ */
