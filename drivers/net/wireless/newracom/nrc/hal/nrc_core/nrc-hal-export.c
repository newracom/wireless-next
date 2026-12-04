// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC HAL Export Functions
 * Exports HAL functions and variables for other modules
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-wim-types.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Common directory headers - Interfaces */
#include "nrc-backend-hif-interface.h"
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"

/* Local module headers */
#include "nrc-hal-ops-impl.h"
#include "nrc-init.h"
#include "wim.h"

/**
 * nrc_hal_core_get_ops - Get HAL operations
 *
 * Returns: HAL operations structure or NULL
 */
struct nrc_hal_ops *nrc_hal_core_get_ops(void)
{
	return READ_ONCE(nrc_g_hal_ops);
}
EXPORT_SYMBOL(nrc_hal_core_get_ops);

/**
 * nrc_hal_core_get_nw - Get network device from WLAN layer
 *
 * Returns: network device pointer or NULL
 */
struct nrc *nrc_hal_core_get_nw(void)
{
	return READ_ONCE(nrc_g_nw_from_wlan);
}
EXPORT_SYMBOL(nrc_hal_core_get_nw);

/**
 * nrc_hal_core_get_hdev - Get HIF device for WLAN early initialization
 *
 * Returns: HIF device pointer or NULL
 */
struct nrc_hif_device *nrc_hal_core_get_hdev(void)
{
	return READ_ONCE(nrc_hal_hdev);
}
EXPORT_SYMBOL(nrc_hal_core_get_hdev);

/**
 * nrc_hal_core_nw_init - Initialize HAL with network device from WLAN
 * @nw: Network device allocated by WLAN layer
 * @hdev: HIF device for initialization
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_core_nw_init(struct nrc *nw, struct nrc_hif_device *hdev)
{
	int ret;

	if (!hdev) {
		ERR("Invalid parameters for HAL-CORE initialization");
		return -EINVAL;
	}


	if (nw) {
		/* Set network device reference for HAL access */
		mutex_lock(&nrc_nw_mutex);
		nrc_g_nw_from_wlan = nw;
		mutex_unlock(&nrc_nw_mutex);

		/* Link network device with HIF device */
		nw->hdev = hdev;
		hdev->nw = nw;

		/* Share params and debug pointers from hdev */
		nw->params = hdev->params;
		nw->debug = hdev->debug;

		/* Note: fw_name and bd_name are already set by frontend's sync_params */
	}

	/* Initialize HAL firmware */
	ret = nrc_hal_fw_init(hdev);
	if (ret) {
		ERR("Failed to initialize HAL firmware: %d", ret);
		mutex_lock(&nrc_nw_mutex);
		nrc_g_nw_from_wlan = NULL;
		mutex_unlock(&nrc_nw_mutex);
		return ret;
	}

	/* Increment frontend count */
	atomic_inc(&hdev->frontend_count);

	return 0;
}
EXPORT_SYMBOL(nrc_hal_core_nw_init);

/**
 * nrc_hal_core_nw_cleanup - Cleanup HAL resources
 * @hdev: HIF device for cleanup
 * @nw: Network device reference being cleaned up
 *
 * Note: Uses reference counting to determine when to perform actual cleanup.
 * Only performs cleanup when the last frontend is unloaded (frontend_count reaches 0).
 */
void nrc_hal_core_nw_cleanup(struct nrc_hif_device *hdev, struct nrc *nw)
{
	int count;

	if (!hdev) {
		return;
	}

	/* Clear network device reference if it matches the one being cleaned up */
	if (nw && hdev->nw == nw) {
		DBG_HIF("Clearing network device reference (frontend unloading)");
		hdev->nw = NULL;

		mutex_lock(&nrc_nw_mutex);
		if (nrc_g_nw_from_wlan == nw)
			nrc_g_nw_from_wlan = NULL;
		mutex_unlock(&nrc_nw_mutex);
	}

	/*
	 * The last frontend stops the HW. hdev->fe_attached (nrc-hal-init.c)
	 * counts the same frontends for their names and BD: keep both in step.
	 */
	count = atomic_dec_return(&hdev->frontend_count);

	if (count < 0) {
		/* Should not happen - reset to 0 */
		ERR("frontend_count went negative, resetting to 0");
		atomic_set(&hdev->frontend_count, 0);
		return;
	}

	if (count == 0) {
		/* Last frontend unloading - perform full HAL/HW stop and cleanup */
		DBG_HIF("Last frontend exiting, stopping HAL and hardware");
		nrc_nw_stop();

		mutex_lock(&nrc_nw_mutex);
		nrc_g_nw_from_wlan = NULL;
		mutex_unlock(&nrc_nw_mutex);

		DBG_HIF("HAL cleanup completed (last frontend unloaded)");
	} else {
		DBG_HIF("Cleanup skipped (%d frontend(s) still active)", count);
	}
}
EXPORT_SYMBOL(nrc_hal_core_nw_cleanup);
