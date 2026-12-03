// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC SPI Backend Debug Implementation
 */

/* Linux kernel headers */
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/math64.h>
#include <linux/spi/spi.h>
#include <linux/version.h>
#include <linux/debugfs.h>

/* Local module headers */
#include "nrc-debug-common.h"
#include "nrc-hif-cspi.h"
#include "nrc-debug.h"
#include "nrc-spi-hif-ops.h"

/* Debug device for this layer; level and mask are module parameters in nrc-spi-params.c */
struct device *nrc_debug_dev;

#ifdef CONFIG_DEBUG_FS
/* nrc/ and nrc/<dev>/ (handed to the HAL and frontends) */
static struct dentry *nrc_dbgfs_root;
static struct dentry *nrc_dbgfs_dev;

/* SPI-specific debug functions now use common debug system */

/* SPI module debug mask control */
static int nrc_spi_debugfs_debug_read(void *data, u64 *val)
{
	*val = nrc_debug_mask;
	return 0;
}

static int nrc_spi_debugfs_debug_write(void *data, u64 val)
{
	nrc_debug_mask = val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_spi_debugfs_debug_fops, nrc_spi_debugfs_debug_read,
			nrc_spi_debugfs_debug_write, "%llu\n");

/* SPI module debug level control */
static int nrc_spi_debugfs_level_read(void *data, u64 *val)
{
	*val = nrc_debug_level;
	return 0;
}

static int nrc_spi_debugfs_level_write(void *data, u64 val)
{
	if (val < NRC_DBG_LEVEL_MAX)
		nrc_debug_level = (enum NRC_DEBUG_LEVEL)val;
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_spi_debugfs_level_fops, nrc_spi_debugfs_level_read,
			nrc_spi_debugfs_level_write, "%llu\n");

/* CSPI status test - read SPI system register to verify communication */
static int nrc_spi_debugfs_cspi_read(void *data, u64 *val)
{
	struct nrc_spi_priv *priv = (struct nrc_spi_priv *)data;
	struct spi_sys_reg sys;
	int ret;

	if (!priv || !priv->spi)
		return -ENODEV;

	/* Read SPI system register to test communication */
	ret = nrc_cspi_read_regs(priv->spi, C_SPI_SYS_REG, (void *)&sys,
				 sizeof(struct spi_sys_reg));
	if (ret) {
		*val = ret;
		return 0;
	}

	/* Return chip_id as success indicator */
	*val = sys.chip_id;
	return 0;
}

static int nrc_spi_debugfs_cspi_write(void *data, u64 val)
{
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_spi_debugfs_cspi_fops, nrc_spi_debugfs_cspi_read,
			nrc_spi_debugfs_cspi_write, "%llu\n");

/* Reset device */
static int nrc_spi_debugfs_reset_read(void *data, u64 *val)
{
	*val = 0;
	return 0;
}

static int nrc_spi_debugfs_reset_write(void *data, u64 val)
{
	nrc_spi_reset_device();
	return 0;
}

DEFINE_SIMPLE_ATTRIBUTE(nrc_spi_debugfs_reset_fops, nrc_spi_debugfs_reset_read,
			nrc_spi_debugfs_reset_write, "%llu\n");
#endif /* CONFIG_DEBUG_FS */

/**
 * nrc_spi_init_debugfs - Create nrc/<dev>/ and the SPI entries in nrc/<dev>/spi/
 * @spi: the SPI device
 *
 * Returns: the nrc/<dev>/ directory, where nrc_core and the frontends add theirs
 */
struct dentry *nrc_spi_init_debugfs(struct spi_device *spi)
{
#ifdef CONFIG_DEBUG_FS
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);
	struct dentry *nrc_spi_debugfs_root;

	nrc_dbgfs_root = debugfs_create_dir("nrc", NULL);
	nrc_dbgfs_dev = debugfs_create_dir(dev_name(&spi->dev), nrc_dbgfs_root);
	nrc_spi_debugfs_root = debugfs_create_dir("spi", nrc_dbgfs_dev);

	/* Create SPI module debug mask control */
	debugfs_create_file("debug_mask", 0600, nrc_spi_debugfs_root, NULL,
			    &nrc_spi_debugfs_debug_fops);

	/* Create SPI module debug level control */
	debugfs_create_file("debug_level", 0600, nrc_spi_debugfs_root, NULL,
			    &nrc_spi_debugfs_level_fops);

	/* Create CSPI status test */
	debugfs_create_file("cspi", 0600, nrc_spi_debugfs_root, priv,
			    &nrc_spi_debugfs_cspi_fops);

	/*
	 * Device reset is a debug/test control, so it is not created in
	 * production builds.
	 */
	if (IS_ENABLED(CONFIG_NRC7394_DEBUG))
		debugfs_create_file("reset", 0600, nrc_spi_debugfs_root, NULL,
				    &nrc_spi_debugfs_reset_fops);

	return nrc_dbgfs_dev;
#else
	return NULL;
#endif
}

void nrc_spi_exit_debugfs(void)
{
#ifdef CONFIG_DEBUG_FS
	debugfs_remove(nrc_dbgfs_dev);
	debugfs_remove(nrc_dbgfs_root);
	nrc_dbgfs_dev = NULL;
	nrc_dbgfs_root = NULL;
#endif
}

