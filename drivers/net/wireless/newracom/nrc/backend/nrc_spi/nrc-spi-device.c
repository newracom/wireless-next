// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC SPI Device Registration Implementation
 */

/* Linux kernel headers */
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/string.h>

/* Common directory headers - Interfaces */
#include "nrc-build-config.h"
#include "nrc-hif.h"
#include "nrc-backend-hif-interface.h"

/* Local module headers */
#include "nrc-debug.h"
#include "nrc-spi-device.h"
#include "nrc-hif-cspi.h"

static struct nrc_spi_device_info g_spi_device_info;
static const struct nrc_spi_core_ops *spi_core_ops;
/* Serialises the device, the HAL registration and attach/detach */
static DEFINE_MUTEX(spi_device_mutex);

/* Attach the HAL once both the device and the HAL are registered */
static int nrc_spi_core_attach(void)
{
	int ret;

	lockdep_assert_held(&spi_device_mutex);

	if (!spi_core_ops || !g_spi_device_info.initialized ||
	    g_spi_device_info.core_attached)
		return 0;

	ret = spi_core_ops->attach(&g_spi_device_info);
	if (ret) {
		ERR("HAL attach failed: %d, reload the HAL module to retry", ret);
		return ret;
	}
	g_spi_device_info.core_attached = true;
	return 0;
}

static void nrc_spi_core_detach(void)
{
	lockdep_assert_held(&spi_device_mutex);

	if (!g_spi_device_info.core_attached)
		return;

	spi_core_ops->detach(&g_spi_device_info);
	g_spi_device_info.core_attached = false;
}

/**
 * nrc_spi_register_device - Register SPI device for HAL layer
 * @spi: SPI device
 * @priv: SPI private data
 * @ops: HIF operations structure
 * @debugfs: the device's debugfs directory, for the HAL and frontends
 *
 * Attaches the HAL when it is already registered. A failed HAL attach keeps
 * the device: reloading the HAL module retries it.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_spi_register_device(struct spi_device *spi, void *priv,
			    struct nrc_hif_ops *ops, struct dentry *debugfs)
{
	mutex_lock(&spi_device_mutex);

	if (g_spi_device_info.initialized) {
		mutex_unlock(&spi_device_mutex);
		ERR("SPI device already registered");
		return -EEXIST;
	}

	g_spi_device_info.spi = spi;
	g_spi_device_info.dev = &spi->dev;
	g_spi_device_info.priv = priv;
	g_spi_device_info.ops = ops;
	g_spi_device_info.debugfs = debugfs;
	g_spi_device_info.initialized = true;

	nrc_spi_core_attach();

	mutex_unlock(&spi_device_mutex);

	return 0;
}

/**
 * nrc_spi_unregister_device - Unregister SPI device
 * @spi: SPI device to unregister
 *
 * Detaches the HAL first, while the device still works.
 */
void nrc_spi_unregister_device(struct spi_device *spi)
{
	mutex_lock(&spi_device_mutex);

	if (g_spi_device_info.initialized && g_spi_device_info.spi == spi) {
		nrc_spi_core_detach();
		memset(&g_spi_device_info, 0, sizeof(g_spi_device_info));
	}

	mutex_unlock(&spi_device_mutex);
}

/**
 * nrc_spi_register_core - Register the HAL with the SPI backend
 * @ops: attach and detach callbacks
 *
 * Attaches right away when the device is already probed, otherwise when it
 * is. Only one HAL can register.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_spi_register_core(const struct nrc_spi_core_ops *ops)
{
	int ret;

	if (!ops || !ops->attach || !ops->detach)
		return -EINVAL;

	mutex_lock(&spi_device_mutex);

	if (spi_core_ops) {
		mutex_unlock(&spi_device_mutex);
		return -EBUSY;
	}

	spi_core_ops = ops;
	ret = nrc_spi_core_attach();
	if (ret)
		spi_core_ops = NULL;

	mutex_unlock(&spi_device_mutex);

	return ret;
}
EXPORT_SYMBOL(nrc_spi_register_core);

/**
 * nrc_spi_unregister_core - Unregister the HAL, detaching it if attached
 * @ops: the callbacks passed to nrc_spi_register_core()
 */
void nrc_spi_unregister_core(const struct nrc_spi_core_ops *ops)
{
	mutex_lock(&spi_device_mutex);

	if (spi_core_ops == ops) {
		nrc_spi_core_detach();
		spi_core_ops = NULL;
	}

	mutex_unlock(&spi_device_mutex);
}
EXPORT_SYMBOL(nrc_spi_unregister_core);
