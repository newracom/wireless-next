// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/gpio.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/slab.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-backend-hif-callback.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"

/* Local module headers */
#include "nrc-fw.h"
#include "nrc-init.h"
#include "nrc-vendor.h"
#include "wim.h"
#include "nrc-debug.h"
#include "hif.h"
#include "nrc-ps.h"
#include "nrc-bd.h"
#include "nrc-tx.h"
#include "nrc-recovery.h"

static void nrc_hal_fw_cleanup(struct nrc_hif_device *hdev);

/**
 * nrc_init_credit_queue - Initialize credit queue management in struct nrc
 * @hdev: pointer to struct nrc_hif_device
 *
 * Initializes the credit queue fields (front, rear, credit_max) based on chip ID.
 * This function replaces the SPI module's spi_set_default_credit function.
 */
static void nrc_init_credit_queue(struct nrc_hif_device *hdev)
{
	int i;
	u16 chip_id;

	if (!hdev) {
		ERR_HIF("Invalid hdev pointer");
		return;
	}

	/* Initialize credit spinlock */
	spin_lock_init(&hdev->credit.lock);

	/* Initialize all arrays to zero */
	for (i = 0; i < CREDIT_QUEUE_MAX; i++) {
		hdev->credit.front[i] = 0;
		hdev->credit.rear[i] = 0;
		hdev->credit.credit_max[i] = 0;
	}

	/* Get chip ID from hdev structure if available, otherwise use default */
	if (hdev && hdev->chip_id != 0) {
		chip_id = hdev->chip_id;
	} else {
		ERR_HIF("Warning - chip ID not available");
		return;
	}

	/* Set credit limits based on chip ID */
	switch (chip_id) {
	case 0x7292:
	case 0x7394:
		hdev->credit.credit_max[0] = CREDIT_AC0;
		hdev->credit.credit_max[1] = CREDIT_AC1_80;
		hdev->credit.credit_max[2] = CREDIT_AC2;
		hdev->credit.credit_max[3] = CREDIT_AC3;
		hdev->credit.credit_max[5] = CREDIT_AC1;

		hdev->credit.credit_max[6] = CREDIT_AC0;
		hdev->credit.credit_max[7] = CREDIT_AC1_80;
		hdev->credit.credit_max[8] = CREDIT_AC2;
		hdev->credit.credit_max[9] = CREDIT_AC3;
		break;

	case 0x7391:
	case 0x7392:
	case 0x4791:
	case 0x5291:
		hdev->credit.credit_max[0] = 4;
		hdev->credit.credit_max[1] = CREDIT_AC1_20;
		hdev->credit.credit_max[2] = 4;
		hdev->credit.credit_max[3] = 4;

		hdev->credit.credit_max[6] = 4;
		hdev->credit.credit_max[7] = CREDIT_AC1_20;
		hdev->credit.credit_max[8] = 4;
		hdev->credit.credit_max[9] = 4;
		break;

	default:
		ERR_HIF("Unknown chip ID 0x%04x, using default credit values",
			chip_id);
		break;
	}

	/* Debug output: single line summary */
	{
		char buf[128];
		int len = 0;

		for (i = 0; i < CREDIT_QUEUE_MAX; i++) {
			if (hdev->credit.credit_max[i] > 0)
				len += scnprintf(buf + len, sizeof(buf) - len,
						 "[%d]=%d ", i,
						 hdev->credit.credit_max[i]);
		}
		DBG(CAT(CREDIT), "credit: %s", buf);
	}
}

#define MAX_RETRY_CNT 3
#define MAX_FW_RETRY_CNT 30

int nrc_nw_start(void)
{
	int ret;
	int retry = 0;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	enum NRC_DRV_STATE current_state;

	if (!hdev) {
		ERR_HIF("Invalid HIF device or ops");
		return -EINVAL;
	}

	/* Ensure firmware structure is initialized (needed for restarts) */
	if (!hdev->fw.priv) {
		WARN_HIF("FW private structure missing, re-initializing...");
		ret = nrc_hal_fw_init(hdev);
		if (ret) {
			ERR_FW("Failed to re-initialize HAL firmware: %d", ret);
			return ret;
		}
	}

	current_state = NRC_HIF_DRV_STATE(hdev);

	/* Check if HAL is already started by another frontend */
	if (current_state != NRC_DRV_INIT) {
		if (current_state >= NRC_DRV_START) {
			VBS_HIF("HAL already started (state=%s).",
				nrc_drv_state_str(current_state));
			return 0;
		} else {
			ERR_HIF("Invalid HIF state for nw_start: %s (%d)",
				nrc_drv_state_str(current_state),
				current_state);
			return -EINVAL;
		}
	}

	/* Perform full initialization */
	INFO("NRC start");

	/* 1st Phase: Hardware Reset and Probe (Handshake)
	 * Integrated from former hal_probe_hif_device logic.
	 * This ensures hardware is alive and chip_id is updated before use. */
	/* a chip left in deep sleep answers the probe only once woken */
	ret = nrc_hal_claim_wake_line(hdev);
	if (ret)
		return ret;

try_probe:
	nrc_hif_ops_reset_device();
	ret = nrc_hif_ops_probe();
	if (ret && retry < MAX_RETRY_CNT) {
		WARN_HIF("Hardware probe failed (ret=%d), retrying... (%d/%d)",
			 ret, retry + 1, MAX_RETRY_CNT);
		retry++;
		goto try_probe;
	}

	if (ret) {
		ERR_HIF("Failed to probe hardware after %d retries: %d",
			MAX_RETRY_CNT, ret);
		return ret;
	}

	/* Initialize/Refresh credit queue based on probed chip_id */
	nrc_init_credit_queue(hdev);

	/* Before the reload skip: a new frontend may bring another bd_name */
	ret = nrc_check_bd(hdev);
	if (ret) {
		ERR_HIF("Failed to load Board Data: %d", ret);
		return -EINVAL;
	}

	/* Check if firmware is already loaded (module reload case) */
	if (READ_ONCE(hdev->fw.loaded)) {
		INFO("Firmware already loaded (%s), skipping download",
		     hdev->params->fw_name);
		NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_START);
		goto skip_fw_download;
	}

	/* Check if HW is in bootloader mode */
	if (hdev->params->fw_name && !nrc_hif_ops_fw_is_boot()) {
		ERR_HIF("Target not in bootloader mode");
		return -EINVAL;
	}

	ret = nrc_fw_load(hdev);
	if (ret != 0) {
		ERR_HIF("Firmware loading failed: %d", ret);
		return ret;
	}

	WRITE_ONCE(hdev->fw.loaded, true);
	INFO("Firmware loaded: %s", hdev->params->fw_name);

skip_fw_download:
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_START);
	ret = nrc_hal_start();
	if (ret) {
		ERR_HIF("Failed to start HAL threads/IRQs: %d", ret);
		goto err_return;
	}

	ret = nrc_fw_start(hdev);
	if (ret) {
		ERR_HIF("Failed to send WIM_CMD_START: %d", ret);
		nrc_hif_dump_slot_credit("NW_START_FAIL");
		goto err_return;
	}

	/* Initialization complete - transition to operational state */
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_RUNNING);

	/* Initialize or reset recovery engine based on start type.
	 * First start: full init. Restart after recovery: reset counters only.
	 * Error counting is always active for monitoring via debugfs. */
	if (!hdev->recovery)
		nrc_recovery_init(hdev);
	else
		nrc_recovery_enable(hdev);

	INFO("HAL started successfully (DRV_RUNNING)");

	return 0;

err_return:
	ERR_HIF("HAL start sequence failed, rolling back...");
	WRITE_ONCE(hdev->fw.loaded, false);
	nrc_hal_stop(hdev);
	nrc_hif_ops_reset_device();
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_INIT);
	return ret;
}

int nrc_nw_start_fusing(void)
{
	int ret;
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR_HIF("Invalid HIF device or ops");
		return -EINVAL;
	}

	INFO("NRC start fusing flash");

	if (!NRC_DRV_IS_INIT(hdev)) {
		ERR_HIF("Invalid DRV state (%s)", NRC_DRV_STATE_STR(hdev));
		return -EINVAL;
	}

	if (hdev->params->dl_name && !nrc_hif_ops_fw_is_boot()) {
		ERR_HIF("Target not in bootloader mode");
		return -EINVAL;
	}

	ret = nrc_fw_fusing(hdev);

	return ret;
}

/**
 * nrc_nw_stop - Stop network operation
 *
 * Performs full HAL and hardware shutdown. Integrated from former cleanup logic.
 *
 * Return: 0 on success, -EINVAL when there is no HIF device.
 */
int nrc_nw_stop(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();

	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return -EINVAL;
	}

	/* Prevent a redundant stop of the hardware, but still release whatever
	 * nrc_hal_fw_init() allocated. A failed hardware probe leaves the state
	 * at NRC_DRV_INIT with fw.priv live, and returning here without the
	 * cleanup below leaked that structure on every failed load.
	 * nrc_hal_fw_cleanup() checks fw.priv itself, so a second call is safe.
	 */
	if (NRC_HIF_DRV_STATE(hdev) == NRC_DRV_INIT ||
	    NRC_HIF_DRV_STATE(hdev) == NRC_DRV_STOP) {
		nrc_hal_fw_cleanup(hdev);
		return 0;
	}

	INFO("Stopping HAL");

	/* Stop FW watchdog before shutdown. Only disabled: TX, RX, PS and
	 * debugfs may still hold it, nrc_hal_hdev_cleanup() frees it.
	 */
	nrc_recovery_wdt_disable(hdev);
	/* Disable recovery before shutdown to prevent new triggers. Not freed
	 * here: other threads may still hold it (nrc_hal_hdev_cleanup frees) */
	nrc_recovery_disable(hdev);

	/* 1. Send WIM_CMD_STOP while state is still RUNNING
	 * This ensures the command is accepted and processed by FW.
	 * Skipped when no FW is on the chip (see nrc_fw.loaded). */
	if (NRC_FW_IS_STARTED(hdev) && READ_ONCE(hdev->fw.loaded)) {
		DBG_HIF("Sending WIM_CMD_STOP before HAL stop");
		nrc_wim_send_cmd(WIM_CMD_STOP, GFP_KERNEL);
		NRC_FW_CLEAR_STARTED(hdev);
	}

	/* 2. Transition to STOP state - prevents further WIM/Data requests */
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_STOP);

	/* 3. Stop HAL (Rx thread, IRQ handling, GPIOs) */
	nrc_hal_stop(hdev);

	/* 4. Reset PS state machine (keep timeout: association sets it again) */
	nrc_ps_write_state(&hdev->ps, NRC_PS_STATE_WAKE);
	hdev->ps.mode = NRC_PS_NONE;
	hdev->ps.modem_enabled = false;
	hdev->ps.wake_pending = false;
	complete_all(&hdev->wake_done);

	/* 5. Cleanup TX queues and other core resources */
	nrc_tx_cleanup_queues();

	/* 6. Physical device reset */
	nrc_hif_ops_reset_device();

	/* 7. Firmware structure cleanup and clear loaded flag */
	nrc_hal_fw_cleanup(hdev);
	WRITE_ONCE(hdev->fw.loaded, false);

	/* 8. Final state transition */
	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_INIT);

	return 0;
}

int nrc_hal_fw_init(struct nrc_hif_device *hdev)
{
	bool fw_was_loaded;

	/* Check if fw_priv is already allocated to prevent double initialization */
	if (hdev->fw.priv) {
		WARN_HAL("FW already initialized, skipping re-initialization");
		return 0;
	}

	NRC_HIF_SET_DRV_STATE(hdev, NRC_DRV_INIT);

	/* Save fw.loaded flag before clearing structure (needed for WLAN module reload) */
	fw_was_loaded = READ_ONCE(hdev->fw.loaded);

	/* Initialize firmware structure */
	memset(&hdev->fw, 0, sizeof(hdev->fw));

	hdev->fw.priv = nrc_fw_alloc();
	if (!hdev->fw.priv) {
		ERR_HIF("Failed to allocate FW private structure");
		return -ENOMEM;
	}

	/* If firmware was already loaded (WLAN module reload case), restore flag */
	if (fw_was_loaded) {
		WRITE_ONCE(hdev->fw.loaded, true);
	}

	/* Initialize firmware state atomics */
	atomic_set(&hdev->fw.state, NRC_FW_NONE);
	atomic_set(&hdev->fw.started, 0);
	atomic_set(&hdev->fw.tx, 0);
	atomic_set(&hdev->fw.rx, 0);

	/* Initialize firmware capabilities */
	hdev->fw.use_ext_lna = false;

	return 0;
}

static void nrc_hal_fw_cleanup(struct nrc_hif_device *hdev)
{
	if (hdev && hdev->fw.priv) {
		/* Release firmware if loaded */
		if (hdev->fw.fw) {
			release_firmware(hdev->fw.fw);
			hdev->fw.fw = NULL;
		}

		/* Cleanup firmware private data */
		nrc_fw_cleanup(hdev->fw.priv);

		/* Clear entire firmware structure except loaded flag (if needed to persist)
		 * Note: nrc_nw_stop explicitly clears loaded flag when full reset is intended. */
		memset(&hdev->fw, 0, sizeof(hdev->fw));
	}
}

/**
 * nrc_params_alloc - Allocate and initialize nrc_params structure
 *
 * Returns: Pointer to allocated nrc_params structure, or NULL on failure
 */
struct nrc_params *nrc_params_alloc(void)
{
	struct nrc_params *params;

	params = kzalloc(sizeof(struct nrc_params), GFP_KERNEL);
	if (!params) {
		ERR_HIF("Failed to allocate nrc_params structure");
		return NULL;
	}

	/* -1: FW default / off, also when no WLAN frontend syncs them */
	params->loc_1m_prim_ch = -1;
	params->bw_4m_2m_prim_loc = -1;

	return params;
}

/**
 * nrc_params_clear_names - Free the file and address strings of nrc_params
 * @params: the parameters
 *
 * The first frontend to attach sets them; with no frontend attached they are
 * cleared so that the next one sets its own.
 */
void nrc_params_clear_names(struct nrc_params *params)
{
	kfree(params->fw_name);
	params->fw_name = NULL;
	kfree(params->bd_name);
	params->bd_name = NULL;
	kfree(params->macaddr);
	params->macaddr = NULL;
	kfree(params->fw_update_name);
	params->fw_update_name = NULL;
	kfree(params->dl_name);
	params->dl_name = NULL;
	kfree(params->bl_name);
	params->bl_name = NULL;
}

/**
 * nrc_params_free - Free nrc_params structure
 * @params: Pointer to nrc_params structure to free
 *
 * Frees all dynamically allocated strings within the structure,
 * then frees the structure itself.
 */
void nrc_params_free(struct nrc_params *params)
{
	if (params) {
		nrc_params_clear_names(params);
		kfree(params);
	}
}

/**
 * nrc_debug_alloc - Allocate and initialize nrc_debug structure
 *
 * Returns: Pointer to allocated nrc_debug structure, or NULL on failure
 */
struct nrc_debug *nrc_debug_alloc(void)
{
	struct nrc_debug *debug;

	debug = kzalloc(sizeof(struct nrc_debug), GFP_KERNEL);
	if (!debug) {
		ERR_HIF("Failed to allocate nrc_debug structure");
		return NULL;
	}

	return debug;
}

/**
 * nrc_debug_free - Free nrc_debug structure
 * @debug: Pointer to nrc_debug structure to free
 */
void nrc_debug_free(struct nrc_debug *debug)
{
	if (debug) {
		/* The loopback timing array hangs off the structure once the
		 * debugfs loopback entry has run, in any build. */
		kfree(debug->time_info_array);
		kfree(debug);
	}
}
