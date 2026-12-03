// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC SPI Module Initialization
 * Handles module loading and unloading for SPI backend
 */

/* Linux kernel headers */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/spi/spi.h>
#include <linux/gpio.h>
#if defined(ANDROID) && defined(CONFIG_PM)
#include <linux/pm_wakeirq.h>
#include <linux/pm_runtime.h>
#endif

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Callback */
#include "nrc-backend-hif-callback.h"
#include "nrc-layers.h"

/* Local module headers */
#include "nrc-hif-cspi.h"
#include "nrc-spi-params.h"
#include "nrc-spi-device.h"
#include "nrc-debug.h"
#include "nrc-spi-hif-ops.h"
#include "nrc-spi-gpio.h"

#ifndef NRC_SPI_USE_DT
/* The device this module made, until it is deleted */
static struct spi_device *g_spi_dev;
static DEFINE_MUTEX(g_spi_dev_lock);

/* A controller deletes its devices when it goes away: forget ours then */
static int nrc_cspi_bus_notify(struct notifier_block *nb, unsigned long action,
			       void *data)
{
	int ret = NOTIFY_DONE;

	if (action != BUS_NOTIFY_DEL_DEVICE)
		return NOTIFY_DONE;

	mutex_lock(&g_spi_dev_lock);
	if (g_spi_dev && data == &g_spi_dev->dev) {
		g_spi_dev = NULL;
		ret = NOTIFY_OK;
	}
	mutex_unlock(&g_spi_dev_lock);
	return ret;
}

static struct notifier_block nrc_cspi_bus_nb = {
	.notifier_call = nrc_cspi_bus_notify,
};

/*
 * Delete the device unless its controller already has. Left open: a controller
 * removed at the same moment (nrc_spi and the controller unloaded together)
 * can delete it between the check and the unregister.
 */
static void nrc_cspi_delete_device(void)
{
	struct spi_device *spi;

	mutex_lock(&g_spi_dev_lock);
	spi = spi_dev_get(g_spi_dev);
	g_spi_dev = NULL;
	mutex_unlock(&g_spi_dev_lock);

	if (spi && device_is_registered(&spi->dev))
		spi_unregister_device(spi);
	spi_dev_put(spi);
}
#endif

/* SPI device ID table */
static const struct spi_device_id nrc_spi_id[] = {{NRC_DRIVER_NAME, 0}, {}};
MODULE_DEVICE_TABLE(spi, nrc_spi_id);

/*
 * struct nrc_spi_priv::reset_gpio only exists on NRC_SPI_USE_DT builds, so
 * every access to it has to be compiled out elsewhere.  Wrap it here once so
 * the reset path below stays free of preprocessor conditionals.
 */
#if defined(NRC_SPI_USE_DT)
static inline bool nrc_dt_reset_present(struct nrc_spi_priv *priv)
{
	return priv->reset_gpio != NULL;
}

static inline void nrc_dt_reset_set(struct nrc_spi_priv *priv, int value)
{
	gpiod_set_value_cansleep(priv->reset_gpio, value);
}
#else
static inline bool nrc_dt_reset_present(struct nrc_spi_priv *priv)
{
	return false;
}

static inline void nrc_dt_reset_set(struct nrc_spi_priv *priv, int value)
{
}
#endif

/*
 * Reset the chip once at probe so that it starts ROM boot from a known state.
 * nrc_cspi_reset() picks the hardware line when the board has one and falls
 * back to the soft reset otherwise. Readiness is only sampled here; the real
 * wait, with escalating windows, happens in spi_hif_probe().
 */
static int nrc_cspi_device_hw_reset(struct nrc_spi_priv *priv)
{
	bool use_param;

	if (!priv) {
		ERR_SPI("Invalid priv pointer");
		return -EINVAL;
	}

	/* DT reset-gpios takes precedence; param GPIO only if DT is absent. */
	use_param = (!nrc_dt_reset_present(priv) && priv->reset_gpio_num >= 0);

	/* No DT reset-gpios and no spi_reset_gpio param: soft-reset only. */
	if (!nrc_dt_reset_present(priv) && !use_param)
		return 0;

	INFO("Resetting device (%s)", use_param ? "param gpio" : "dt gpio");

	/* Assert (Active Low) */
	if (use_param)
		nrc_gpio_set_value(priv->reset_gpio_num, 0);
	else
		nrc_dt_reset_set(priv, 1);
	msleep(10); /* 10ms assert */

	/* Deassert */
	if (use_param)
		nrc_gpio_set_value(priv->reset_gpio_num, 1);
	else
		nrc_dt_reset_set(priv, 0);

	/* Settle, then poll for the chip to respond (ROM-boot is confirmed
	 * later in spi_hif_probe()). */
	msleep(NRC_HW_RESET_SETTLE_MS);

	if (nrc_spi_hif_wait_rom_boot(priv->spi, &priv->hw.sys,
				      NRC_HW_RESET_READY_TIMEOUT_MS, false))
		WARN_SPI("Device not responding %dms after reset; probe will keep waiting",
			 NRC_HW_RESET_SETTLE_MS +
				 NRC_HW_RESET_READY_TIMEOUT_MS);
	else
		INFO("Device reset completed");
	return 0;
}

/**
 * nrc_cspi_probe - SPI device probe function
 * @spi: SPI device to probe
 *
 * Returns: 0 on success, negative error code on failure
 */
static int nrc_cspi_probe(struct spi_device *spi)
{
	struct nrc_spi_priv *priv;
	int ret = 0;

	/* The driver keeps its device state in globals: one device only */
	priv = nrc_spi_get_priv();
	if (priv) {
		dev_err(&spi->dev, "only one device is supported, %s is in use\n",
			dev_name(&priv->spi->dev));
		return -EBUSY;
	}

	nrc_dbg_init(&spi->dev);

	INFO("Probe nrc spi device");

#ifdef ANDROID
#ifdef CONFIG_PM
	INFO("[%s,L%d] device_init_wakeup spi->irq:%d", __func__, __LINE__,
	     spi->irq);
	device_init_wakeup(&spi->dev, true);
	dev_pm_set_wake_irq(&spi->dev, spi->irq);
#ifdef ANDROID_SP01
	pm_runtime_disable(spi->controller->dev.parent);

#ifdef CONFIG_PM_SLEEP
	spi_master_suspend(spi->controller);
	pm_generic_resume(spi->controller->dev.parent);
#endif

	pm_generic_runtime_resume(spi->controller->dev.parent);
	spi->controller->auto_runtime_pm = false;
#endif
	spi->controller->rt = true;
#endif
#endif

	priv = nrc_cspi_alloc(spi);
	if (!priv) {
		ERR("Failed to nrc_cspi_alloc");
		ret = -ENOMEM;
		goto err_wakeup;
	}

	ret = nrc_cspi_gpio_alloc(spi);
	if (ret) {
		dev_err_probe(&spi->dev, ret, "reset or IRQ GPIO\n");
		goto err_cspi_free;
	}

	/*
	 * Publish priv before the reset. nrc_spi_read_sys_reg() and
	 * nrc_spi_hif_wait_rom_boot() reach priv through spi_get_drvdata(), and
	 * they use priv->boot_poll to suppress the read failures that are
	 * expected while the target comes up. Setting it afterwards left that
	 * suppression inoperative, so the readiness poll flooded the log with
	 * rate-limited errors and the real poll count became unknowable.
	 */
	spi_set_drvdata(spi, priv);

	nrc_cspi_device_hw_reset(priv);

	/* Set before the HAL attaches: its HIF ops reach priv through it */
	nrc_g_spi_priv = priv;

	/* Register the device; this attaches the HAL if it is loaded */
	ret = nrc_spi_register_device(spi, priv, nrc_spi_get_hif_ops(),
				      nrc_spi_init_debugfs(spi));
	if (ret) {
		ERR("Failed to register SPI device for HAL layer");
		goto err_debugfs;
	}

	INFO("NRC SPI device registered successfully for HAL layer");
	return 0;

err_debugfs:
	nrc_g_spi_priv = NULL;
	nrc_spi_exit_debugfs();
	nrc_cspi_gpio_free(spi);
err_cspi_free:
	nrc_cspi_free(priv);
err_wakeup:
	spi_set_drvdata(spi, NULL);
#ifdef ANDROID
#ifdef CONFIG_PM
	dev_pm_clear_wake_irq(&spi->dev);
	device_init_wakeup(&spi->dev, false);
#endif
#endif
	return ret;
}

/**
 * nrc_cspi_remove - SPI device remove function
 * @spi: SPI device to remove
 *
 * Returns: 0 on older kernels, void on newer kernels
 */
#if KERNEL_VERSION(5, 18, 0) > LINUX_VERSION_CODE
static int nrc_cspi_remove(struct spi_device *spi)
#else
static void nrc_cspi_remove(struct spi_device *spi)
#endif
{
	struct nrc_spi_priv *priv;

#ifdef ANDROID
#ifdef CONFIG_PM
	dev_pm_clear_wake_irq(&spi->dev);
	device_init_wakeup(&spi->dev, false);
#endif
#endif
	INFO("Remove nrc spi device");

	/* Detach the HAL while the device still works */
	nrc_spi_unregister_device(spi);

	/* Cleanup SPI debugfs */
	nrc_spi_exit_debugfs();

	priv = spi_get_drvdata(spi);
	if (!priv) {
		WARN_SPI("SPI device data is NULL");
#if KERNEL_VERSION(5, 18, 0) > LINUX_VERSION_CODE
		return 0;
#else
		return;
#endif
	}

	/* Force IRQ cleanup if the frontend was not stopped first (e.g. SPI
	 * device removed on reboot while the driver is still up). */
	nrc_spi_free_irq(priv);

	/* Threads still running after the HAL detach: stop them while priv is
	 * still valid */
	if (priv->kthread || priv->polling_kthread) {
		WARN_SPI("threads still running after HAL detach");
		nrc_spi_stop_threads(priv);
	}

	/* Cancel any pending work, after the threads that can queue it */
	cancel_delayed_work_sync(&priv->work);

	/* Cleanup power save GPIO if it was allocated */
	if (priv->power_save_gpio_allocated &&
	    priv->power_save_gpio_number > 0) {
		INFO("SPI: Freeing power save GPIO %d during module unload",
		     priv->power_save_gpio_number);
		nrc_gpio_free(priv->power_save_gpio_number);
		priv->power_save_gpio_allocated = false;
		priv->power_save_gpio_number = -1;
	}

	spi_set_drvdata(spi, NULL);
	nrc_g_spi_priv = NULL; /* Clear global reference */

	nrc_cspi_gpio_free(spi);
	nrc_cspi_free(priv);

	INFO("NRC SPI device removed successfully");
#if KERNEL_VERSION(5, 18, 0) > LINUX_VERSION_CODE
	return 0;
#endif
}

/* SPI driver structure */
static struct spi_driver nrc_cspi_driver = {
	.id_table = nrc_spi_id,
	.probe = nrc_cspi_probe,
	.remove = nrc_cspi_remove,
	.driver =
		{
			.name = NRC_DRIVER_NAME,
			/* nrc_core and the frontends hold the device */
			.suppress_bind_attrs = true,
		},
};

/**
 * nrc_cspi_init - Initialize NRC SPI module
 *
 * Returns: 0 on success, negative error code on failure
 */
int __init nrc_cspi_init(void)
{
#ifndef NRC_SPI_USE_DT
	struct spi_device *spi;
#endif
	int ret = 0;

	/* Initialize SPI parameters */
	nrc_spi_params_init();

#ifndef NRC_SPI_USE_DT
	ret = bus_register_notifier(&spi_bus_type, &nrc_cspi_bus_nb);
	if (ret)
		return ret;

	/* Created unlocked: adding it calls the bus notifiers, ours takes the lock */
	spi = nrc_create_spi_device();
	if (spi == ERR_PTR(-EBUSY))
		INFO("SPI%d.%d already exists (DT): binding to it",
		     nrc_spi_bus_num, nrc_spi_cs_num);
	else if (IS_ERR(spi))
		WARN_SPI("no SPI device: nothing attaches until a reload with its controller up");
	if (IS_ERR(spi))
		spi = NULL;
	mutex_lock(&g_spi_dev_lock);
	g_spi_dev = spi;
	mutex_unlock(&g_spi_dev_lock);
#endif

	/* The HAL attaches from probe; no device means nothing attaches */
	ret = spi_register_driver(&nrc_cspi_driver);
	if (ret) {
		ERR("Failed to register SPI driver(%s): %d",
		    nrc_cspi_driver.driver.name, ret);
		goto delete_device;
	}

	return 0;

delete_device:
#ifndef NRC_SPI_USE_DT
	nrc_cspi_delete_device();
	bus_unregister_notifier(&spi_bus_type, &nrc_cspi_bus_nb);
#endif
	return ret;
}

/**
 * nrc_cspi_exit - Cleanup NRC SPI module
 */
void nrc_cspi_exit(void)
{
#ifndef NRC_SPI_USE_DT
	nrc_cspi_delete_device();
	bus_unregister_notifier(&spi_bus_type, &nrc_cspi_bus_nb);
#endif
	spi_unregister_driver(&nrc_cspi_driver);
}
