// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC HAL Module Initialization
 * Handles module loading and unloading for HAL core
 */

/* Linux kernel headers */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>

/* Common directory headers - Interfaces */
#include "nrc-build-config.h"
#include "nrc-layers.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-params.h"

/* Local module headers */
#include "nrc-hal-ops-impl.h"
#include "hif.h"
#include "nrc-bd.h"
#include "nrc-init.h"
#include "nrc-debug.h"
#include "nrc-ps.h"
#include "nrc-recovery.h"

/* Global HAL operations */
struct nrc_hal_ops *nrc_g_hal_ops;
/* Protects nrc_g_hal_ops */
DEFINE_MUTEX(nrc_hal_ops_mutex);

/* Global network device (set by WLAN layer) */
struct nrc *nrc_g_nw_from_wlan;
/* Protects nrc_g_nw_from_wlan */
DEFINE_MUTEX(nrc_nw_mutex);

/* The attached HIF device; one device only */
struct nrc_hif_device *nrc_hal_hdev;

/*
 * Under nrc_hal_fe_mutex: the registered frontends (driver-level) and the
 * device they attach to, set while the HAL is attached and not detaching.
 * Which frontends are attached is kept per device (hdev->fe_attached).
 */
static const struct nrc_hal_frontend_ops *nrc_hal_fe_ops[NRC_FRONTEND_MAX];
static struct nrc_hif_device *nrc_hal_fe_hdev;
static DEFINE_MUTEX(nrc_hal_fe_mutex);
static const char *const nrc_hal_fe_name[NRC_FRONTEND_MAX] = {
	[NRC_FRONTEND_WLAN] = "WLAN",
	[NRC_FRONTEND_MCP] = "MCP",
};

/*
 * With no frontend left, drop what the last one chose: its file names and the
 * board data loaded from its bd_name, so the next frontend loads its own.
 * hdev->frontend_count (nrc_hal_core_nw_cleanup) counts the same frontends to
 * stop the HW: keep both in step.
 */
static void nrc_hal_fe_forget(struct nrc_hif_device *hdev)
{
	if (hdev->fe_attached)
		return;
	nrc_params_clear_names(hdev->params);
	nrc_bd_free(hdev);
}

/* Attach a registered frontend to the device once the HAL is attached */
static int nrc_hal_fe_attach(struct nrc_hif_device *hdev,
			     enum nrc_frontend_type type)
{
	int ret;

	lockdep_assert_held(&nrc_hal_fe_mutex);

	if (!hdev || !nrc_hal_fe_ops[type] || test_bit(type, &hdev->fe_attached))
		return 0;

	ret = nrc_hal_fe_ops[type]->attach(hdev);
	if (ret) {
		ERR_HIF("%s attach failed: ret=%d, reload it to retry",
			nrc_hal_fe_name[type], ret);
		/* What it set (e.g. fw_name) must not outlive it */
		nrc_hal_fe_forget(hdev);
		return ret;
	}
	__set_bit(type, &hdev->fe_attached);
	return 0;
}

static void nrc_hal_fe_detach(struct nrc_hif_device *hdev,
			      enum nrc_frontend_type type)
{
	lockdep_assert_held(&nrc_hal_fe_mutex);

	if (!test_bit(type, &hdev->fe_attached))
		return;

	nrc_hal_fe_ops[type]->detach(hdev);
	__clear_bit(type, &hdev->fe_attached);
	nrc_hal_fe_forget(hdev);
}

/**
 * nrc_hal_register_frontend - Register a frontend with the HAL
 * @type: which frontend
 * @ops: attach and detach callbacks
 *
 * Attaches right away when the HAL is attached, otherwise when it is.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_hal_register_frontend(enum nrc_frontend_type type,
			      const struct nrc_hal_frontend_ops *ops)
{
	int ret;

	if (type >= NRC_FRONTEND_MAX || !ops || !ops->attach || !ops->detach)
		return -EINVAL;

	mutex_lock(&nrc_hal_fe_mutex);

	if (nrc_hal_fe_ops[type]) {
		mutex_unlock(&nrc_hal_fe_mutex);
		return -EBUSY;
	}

	nrc_hal_fe_ops[type] = ops;
	ret = nrc_hal_fe_attach(nrc_hal_fe_hdev, type);
	if (ret)
		nrc_hal_fe_ops[type] = NULL;

	mutex_unlock(&nrc_hal_fe_mutex);

	return ret;
}
EXPORT_SYMBOL(nrc_hal_register_frontend);

/**
 * nrc_hal_unregister_frontend - Unregister a frontend, detaching it if attached
 * @type: which frontend
 * @ops: the callbacks passed to nrc_hal_register_frontend()
 */
void nrc_hal_unregister_frontend(enum nrc_frontend_type type,
				 const struct nrc_hal_frontend_ops *ops)
{
	if (type >= NRC_FRONTEND_MAX)
		return;

	mutex_lock(&nrc_hal_fe_mutex);

	if (nrc_hal_fe_ops[type] == ops) {
		if (nrc_hal_fe_hdev)
			nrc_hal_fe_detach(nrc_hal_fe_hdev, type);
		nrc_hal_fe_ops[type] = NULL;
	}

	mutex_unlock(&nrc_hal_fe_mutex);
}
EXPORT_SYMBOL(nrc_hal_unregister_frontend);

/*
 * Register HAL operations
 */
static int nrc_hal_register_ops(struct nrc_hal_ops *ops)
{
	int ret = 0;

	mutex_lock(&nrc_hal_ops_mutex);
	if (nrc_g_hal_ops) {
		ERR("HAL ops already registered");
		ret = -EEXIST;
	} else {
		nrc_g_hal_ops = ops;
	}
	mutex_unlock(&nrc_hal_ops_mutex);

	return ret;
}

/*
 * Unregister HAL operations
 */
static void nrc_hal_unregister_ops(void)
{
	mutex_lock(&nrc_hal_ops_mutex);
	nrc_g_hal_ops = NULL;
	mutex_unlock(&nrc_hal_ops_mutex);
}

/**
 * nrc_hal_hdev_init - Initialize hdev workqueues and core resources
 * @hdev: HIF device structure
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_hal_hdev_init(struct nrc_hif_device *hdev)
{
	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return -EINVAL;
	}

	/* WLAN frontend workqueue */
	hdev->workqueue =
		alloc_workqueue("nrc_wlan_wq", WQ_UNBOUND | WQ_HIGHPRI, 1);
	if (!hdev->workqueue) {
		ERR_HIF("Failed to create WLAN workqueue");
		return -ENOMEM;
	}

	/* MCP frontend workqueue */
	hdev->mcp_workqueue =
		alloc_workqueue("nrc_mcp_wq", WQ_UNBOUND | WQ_HIGHPRI, 1);
	if (!hdev->mcp_workqueue) {
		ERR_HIF("Failed to create MCP workqueue");
		destroy_workqueue(hdev->workqueue);
		hdev->workqueue = NULL;
		return -ENOMEM;
	}

	hdev->event_workqueue =
		alloc_workqueue("nrc_event_wq", WQ_UNBOUND | WQ_HIGHPRI, 1);
	if (!hdev->event_workqueue) {
		ERR_HIF("Failed to create event workqueue");
		destroy_workqueue(hdev->mcp_workqueue);
		destroy_workqueue(hdev->workqueue);
		hdev->mcp_workqueue = NULL;
		hdev->workqueue = NULL;
		return -ENOMEM;
	}

	/* Initialize additional hdev components */
	nrc_backend_set_hal_core_refs(hdev);
	nrc_core_init_debugfs(hdev);

	INFO("HIF device resources initialized successfully");
	return 0;
}

/**
 * nrc_hal_hdev_cleanup - Clean up hdev workqueues and core resources
 * @hdev: HIF device structure
 */
static void nrc_hal_hdev_cleanup(struct nrc_hif_device *hdev)
{
	if (!hdev) {
		ERR_HIF("Invalid HIF device");
		return;
	}

	/* Flush and destroy workqueues in reverse order */
	if (hdev->event_workqueue) {
		flush_workqueue(hdev->event_workqueue);
		destroy_workqueue(hdev->event_workqueue);
		hdev->event_workqueue = NULL;
	}

	/* MCP frontend workqueue */
	if (hdev->mcp_workqueue) {
		flush_workqueue(hdev->mcp_workqueue);
		destroy_workqueue(hdev->mcp_workqueue);
		hdev->mcp_workqueue = NULL;
	}

	/* WLAN frontend workqueue */
	if (hdev->workqueue) {
		flush_workqueue(hdev->workqueue);
		destroy_workqueue(hdev->workqueue);
		hdev->workqueue = NULL;
	}

	/* Clean up additional hdev components */
	nrc_core_exit_debugfs();
	/* After debugfs: its recovery file reads the watchdog */
	nrc_recovery_wdt_deinit(hdev);
	/* After the workqueues, debugfs and the watchdog (its bark starts a
	 * recovery): the last users of hdev->recovery */
	nrc_recovery_deinit(hdev);

	INFO("HIF device resources cleaned up");
}

/*
 * nrc_hal_attach - Attach the HAL to the probed SPI device
 * @spi_info: the device, its private data, HIF ops and debugfs directory
 *
 * Called by the backend under its device lock: do not call back into it.
 */
static int nrc_hal_attach(const struct nrc_spi_device_info *spi_info)
{
	int ret;
	int type;
	struct nrc_hif_device *hdev;

	/* Log through the HIF (SPI) device */
	nrc_dbg_init(spi_info->dev);
	INFO("HIF device found: %s", dev_name(spi_info->dev));

	hdev = nrc_hif_alloc(get_device(spi_info->dev), spi_info->priv,
			     spi_info->ops);
	if (!hdev) {
		ERR_HIF("Failed to allocate HIF device");
		put_device(spi_info->dev);
		return -ENOMEM;
	}
	hdev->debugfs = spi_info->debugfs;

	/* Initialize HAL components */
	ret = nrc_hal_callback_init();
	if (ret) {
		ERR_HIF("Failed to initialize HAL callback system: %d", ret);
		goto err_hif_free;
	}

	/* Register default HAL operations */
	ret = nrc_hal_register_ops(nrc_hal_get_default_ops());
	if (ret) {
		ERR_HIF("Failed to register HAL operations: %d", ret);
		goto err_callback_cleanup;
	}

	/* Initialize hdev workqueues and core resources (HW probe is delayed until nw_start) */
	ret = nrc_hal_hdev_init(hdev);
	if (ret) {
		ERR_HIF("Failed to initialize hdev resources: %d", ret);
		goto err_unregister_ops;
	}

	/* Publish the HIF device only once it is fully set up */
	WRITE_ONCE(nrc_hal_hdev, hdev);

	INFO("NRC HAL attached");

	/*
	 * Attach the frontends already registered, WLAN first. A failure
	 * leaves that frontend unattached until it is reloaded or the device
	 * is attached again; the HAL and the other frontend stay up.
	 */
	mutex_lock(&nrc_hal_fe_mutex);
	nrc_hal_fe_hdev = hdev;
	for (type = 0; type < NRC_FRONTEND_MAX; type++)
		nrc_hal_fe_attach(hdev, type);
	mutex_unlock(&nrc_hal_fe_mutex);

	return 0;

err_unregister_ops:
	nrc_hal_unregister_ops();
err_callback_cleanup:
	nrc_hal_callback_cleanup();
err_hif_free:
	nrc_hif_free(hdev);
	put_device(spi_info->dev);
	return ret;
}

/*
 * nrc_hal_detach - Detach the HAL from the SPI device
 * @spi_info: the device nrc_hal_attach() was given
 *
 * Called by the backend under its device lock, before the device goes away.
 */
static void nrc_hal_detach(const struct nrc_spi_device_info *spi_info)
{
	struct nrc_hif_device *hdev = nrc_hal_hdev;
	int type;

	/* The frontends go first, in reverse attach order, while all works */
	mutex_lock(&nrc_hal_fe_mutex);
	nrc_hal_fe_hdev = NULL;
	for (type = NRC_FRONTEND_MAX - 1; type >= 0; type--)
		nrc_hal_fe_detach(hdev, type);
	mutex_unlock(&nrc_hal_fe_mutex);

	/* Ensure device is awake before cleanup to prevent SPI errors */
	if (!NRC_PS_IS_AWAKE(hdev)) {
		DBG_PS("HAL remove: Device not awake, requesting wake before cleanup");
		nrc_ps_request_wake_sync(hdev, 2000,
					 NRC_PS_REASON_HAL_SHUTDOWN);
	}
	/* A wake still WAKING has the wake watchdog armed: stop it before the
	 * hdev teardown below (nrc_hif_free cancels it only after that) */
	nrc_ps_wake_wd_cancel_sync();

	/*
	 * Stop the backend's events before what they use goes away: this
	 * waits for a call into the HAL still running.
	 */
	nrc_hal_callback_cleanup();

	/* Clear network device reference */
	nrc_g_nw_from_wlan = NULL;

	/* Unregister HAL operations */
	nrc_hal_unregister_ops();

	/* Perform device reset before module cleanup */
	nrc_hif_ops_reset_device();

	/* Clean up hdev resources and free HIF device
	 * Note: During this call, hdev is still valid and nrc_hal_core_get_hdev()
	 * will return the valid hdev pointer. This allows GPIO cleanup to work. */
	nrc_hal_hdev_cleanup(hdev);
	nrc_hif_free(hdev);

	/*
	 * Clear only after the cleanup above, which reaches hdev through
	 * nrc_hal_core_get_hdev()
	 */
	WRITE_ONCE(nrc_hal_hdev, NULL);

	INFO("NRC HAL detached");
	nrc_dbg_init(NULL);
	put_device(spi_info->dev);
}

static const struct nrc_spi_core_ops nrc_hal_core_ops = {
	.attach = nrc_hal_attach,
	.detach = nrc_hal_detach,
};

/**
 * nrc_core_init - Initialize NRC HAL core module
 *
 * Returns: 0 on success, negative error code on failure
 */
int __init nrc_core_init(void)
{
	int ret;

	/* Attaches now if the SPI device is probed, else when it is */
	ret = nrc_spi_register_core(&nrc_hal_core_ops);
	if (ret)
		ERR_HIF("Failed to register HAL with the SPI backend: %d", ret);
	return ret;
}

/**
 * nrc_core_exit - Cleanup NRC HAL core module
 */
void nrc_core_exit(void)
{
	nrc_spi_unregister_core(&nrc_hal_core_ops);
}

/*
 * Files this module requests through request_firmware(): the firmware image in
 * nrc_fw_check_file() and the board data in nrc-bd.c. Declared so that
 * initramfs and packaging tools can discover them; the fw_name and bd_name
 * module parameters still decide what is actually loaded.
 */
MODULE_FIRMWARE(NRC_DEFAULT_FW_NAME);
MODULE_FIRMWARE(NRC_DEFAULT_BD_NAME);
