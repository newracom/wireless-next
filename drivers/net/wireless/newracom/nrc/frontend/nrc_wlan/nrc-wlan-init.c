// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN Frontend Module Init
 */

/* Linux kernel headers */
#include <linux/init.h>
#include <linux/module.h>

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Common directory headers - Interfaces */
#include "nrc-hal-core-callback.h"
#include "nrc-hal-core-interface.h"
#include "nrc-ps-common.h"
#include "nrc-hif.h"
#include "nrc-layers.h"

/* Local module headers */
#include "nrc-wlan-post-init.h"
#include "nrc-mac80211.h"
#include "nrc-wlan-callback.h"
#include "nrc-wlan-hal-init.h"

/* Attach to the HAL: runs from nrc_hal_register_frontend() or HAL attach */
static int nrc_wlan_attach(struct nrc_hif_device *hdev)
{
	int ret;

	/* Early HAL initialization from WLAN layer */
	ret = nrc_wlan_hal_early_init(hdev);
	if (ret) {
		ERR("Failed to perform early HAL initialization: %d", ret);
		return ret;
	}

	/* Initialize WLAN callback system */
	ret = nrc_wlan_callback_init();
	if (ret) {
		ERR("Failed to initialize WLAN callback system: %d", ret);
		nrc_wlan_hal_early_cleanup();
		return ret;
	}

	/* Get network device from WLAN layer and initialize frontend components */
	ret = nrc_wlan_post_hal_init(false);
	if (ret) {
		ERR("Failed to initialize frontend components: %d", ret);
		nrc_wlan_callback_cleanup();
		nrc_wlan_hal_early_cleanup();
		return ret;
	}

	INFO("NRC WLAN Frontend subsystem initialized");
	return 0;
}

/* Detach from the HAL, before it or this module goes away */
static void nrc_wlan_detach(struct nrc_hif_device *hdev)
{
	struct nrc *nw;

	/* Unload begins: nrc_ps_dyn_start arms no timer */
	nw = nrc_wlan_get_nw();
	if (nw)
		atomic_set(&nw->hw_unregistering, 1);

	/* Ensure device is awake before cleanup */
	if (!NRC_PS_IS_AWAKE(hdev)) {
		DBG_PS("WLAN exit: Device not awake, requesting wake");
		nrc_hal_ops_ps_request_wake(2000, NRC_PS_REASON_HAL_SHUTDOWN);
	}

	/* Stop the HAL's events first: the cleanup below tears down netlink,
	 * the TX tasklet and the mac80211 hw that the RX and TX-status
	 * handlers use, and unregistering waits for a handler still running.
	 * Frames that arrive from here on are dropped by the HAL. */
	nrc_wlan_callback_cleanup();

	nrc_wlan_post_hal_cleanup(false);

	nrc_wlan_hal_early_cleanup();

	INFO_WLAN("NRC WLAN Frontend subsystem cleaned up");
}

static const struct nrc_hal_frontend_ops nrc_wlan_fe_ops = {
	.attach = nrc_wlan_attach,
	.detach = nrc_wlan_detach,
};

/**
 * nrc_wlan_init - Initialize NRC WLAN frontend module
 *
 * Attaches now if the HAL is attached, else when it is.
 *
 * Returns: 0 on success, negative error code on failure
 */
int __init nrc_wlan_init(void)
{
	return nrc_hal_register_frontend(NRC_FRONTEND_WLAN, &nrc_wlan_fe_ops);
}

/**
 * nrc_wlan_exit - Cleanup NRC WLAN frontend module
 */
void nrc_wlan_exit(void)
{
	nrc_hal_unregister_frontend(NRC_FRONTEND_WLAN, &nrc_wlan_fe_ops);
}
