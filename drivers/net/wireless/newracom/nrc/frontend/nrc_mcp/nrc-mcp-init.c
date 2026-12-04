// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC MCP Module Initialization
 * Handles module loading and unloading for MCP module
 */

/* Linux kernel headers */
#include <linux/init.h>
#include <linux/module.h>

/* Common directory headers */
#include "nrc.h"
#include "mcp.h"
#include "nrc-hif.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-interface.h"
#include "nrc-layers.h"

/* Local module headers */
#include "nrc-mcp-init.h"
#include "nrc-mcp-params.h"
#include "nrc-mcp-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-netlink-driver.h"
#include "nrc-debug.h"

/* Global MCP device */
static struct mcp_priv *g_mcp_dev = NULL;

static struct mcp_priv *nrc_mcp_alloc(struct nrc_hif_device *hdev)
{
	struct mcp_priv *mcp;

	if (!hdev) {
		ERR("Invalid HIF device");
		return NULL;
	}

	mcp = kzalloc(sizeof(struct mcp_priv), GFP_KERNEL);
	if (!mcp) {
		ERR("Failed to allocate MCP structure");
		return NULL;
	}

	mcp->hdev = hdev;

	mcp->params = hdev->params;
	mcp->debug = hdev->debug;

	nrc_mcp_sync_params(mcp);

	return mcp;
}

static void nrc_mcp_free(struct mcp_priv *mcp)
{
	if (!mcp)
		return;

	mcp->params = NULL;
	mcp->debug = NULL;

	kfree(mcp);
}

struct mcp_priv *nrc_mcp_get_device(void)
{
	return g_mcp_dev;
}

/* Attach to the HAL: runs from nrc_hal_register_frontend() or HAL attach */
static int nrc_mcp_attach(struct nrc_hif_device *hdev)
{
	int ret;

	/* Log through the HIF (SPI) device */
	nrc_dbg_init(hdev->dev);

	/* 1. Allocate MCP device structure */
	g_mcp_dev = nrc_mcp_alloc(hdev);
	if (!g_mcp_dev) {
		ERR("Failed to allocate MCP device");
		return -ENOMEM;
	}

	/* Initialize MCP callback system */
	ret = nrc_mcp_callback_init();
	if (ret) {
		ERR("Failed to initialize callback system: %d", ret);
		goto err_free_mcp;
	}

	/* 2. Initialize HAL core with MCP device (allocates hdev->fw.priv if needed) */
	ret = nrc_hal_core_nw_init(NULL, hdev);
	if (ret) {
		ERR("Failed to initialize HAL core: %d", ret);
		goto err_cleanup_callback;
	}

	/* 3. Initialize netlink interface */
	ret = nrc_mcp_netlink_driver_init(hdev);
	if (ret) {
		ERR("Failed to initialize netlink interface: %d", ret);
		goto err_cleanup_hal;
	}

	/* 4. Start network device through HAL ops wrapper */
	if (!hdev->started) {
		ret = nrc_hal_ops_nw_start();
		if (ret) {
			ERR("Failed to start network device: %d", ret);
			goto err_cleanup_netlink;
		}
	}

	/* 5. Initialize debugfs for SKB monitoring */
	nrc_mcp_init_debugfs(g_mcp_dev);

	INFO("NRC MCP Module initialized successfully");
	return 0;

err_cleanup_netlink:
	/* As on exit: the HAL's events stop before the netlink families they
	 * are relayed to are removed. */
	nrc_mcp_callback_cleanup();
	nrc_mcp_netlink_driver_exit();
	nrc_hal_core_nw_cleanup(hdev, NULL);
	goto err_free_mcp;
err_cleanup_hal:
	nrc_hal_core_nw_cleanup(hdev, NULL);
err_cleanup_callback:
	nrc_mcp_callback_cleanup();
err_free_mcp:
	/* The callback was live on the paths that reach here through a
	 * cleanup label, so the HAL may have created station-table entries
	 * before the failure. The normal flush is in nrc_mcp_exit_debugfs(),
	 * which these paths never reach; call it now (the events are already
	 * stopped). debugfs itself was never set up here, so this only
	 * flushes the table. */
	nrc_mcp_exit_debugfs(g_mcp_dev);
	nrc_mcp_free(g_mcp_dev);
	g_mcp_dev = NULL;
	return ret;
}

/* Detach from the HAL, before it or this module goes away */
static void nrc_mcp_detach(struct nrc_hif_device *hdev)
{
	/* Stop the HAL's events first: its RX handler relays frames to the
	 * netlink families removed below, and it also re-populates the
	 * station table that nrc_mcp_exit_debugfs() flushes - so a frame or
	 * slot-presence event arriving between the flush and this cleanup
	 * would re-create an entry that then leaks at rmmod. Unregistering
	 * waits for a handler still running; frames that arrive from here on
	 * are dropped by the HAL. */
	nrc_mcp_callback_cleanup();

	/* Cleanup debugfs (also flushes the now-quiet station table) */
	if (g_mcp_dev) {
		nrc_mcp_exit_debugfs(g_mcp_dev);
	}

	/* Cleanup netlink interface */
	nrc_mcp_netlink_driver_exit();

	/* Cleanup HAL core resources */
	nrc_hal_core_nw_cleanup(hdev, NULL);

	/* Free MCP device */
	if (g_mcp_dev) {
		nrc_mcp_free(g_mcp_dev);
		g_mcp_dev = NULL;
	}

	INFO("NRC MCP Module cleaned up");
}

static const struct nrc_hal_frontend_ops nrc_mcp_fe_ops = {
	.attach = nrc_mcp_attach,
	.detach = nrc_mcp_detach,
};

/**
 * nrc_mcp_init - Initialize NRC MCP module
 *
 * Returns: 0 on success, negative error code on failure
 */
int __init nrc_mcp_init(void)
{
	return nrc_hal_register_frontend(NRC_FRONTEND_MCP, &nrc_mcp_fe_ops);
}

/**
 * nrc_mcp_exit - Cleanup NRC MCP module
 */
void nrc_mcp_exit(void)
{
	nrc_hal_unregister_frontend(NRC_FRONTEND_MCP, &nrc_mcp_fe_ops);
}
