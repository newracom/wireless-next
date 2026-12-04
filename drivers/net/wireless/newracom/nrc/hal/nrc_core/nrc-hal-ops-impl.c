// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC HAL Operations Implementation
 */

#include <linux/kernel.h>
#include <linux/module.h>
#include <net/mac80211.h>

#include "nrc-hal-ops-impl.h"
#include "nrc-hal-core-interface.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-init.h"
#include "wim.h"
#include "nrc-bd.h"
#include "nrc-debug.h"
#include "hif.h"
#include "nrc-ps.h"
#include "nrc-tx.h"

/* ===========================================================================
 * Network Device Operations Implementation
 * =========================================================================== */

/**
 * nrc_hal_nw_start_impl - Start network device implementation
 *
 * Return: 0 on success, negative errno on failure.
 */
static int nrc_hal_nw_start_impl(void)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	if (!hdev) {
		ERR_HIF("Invalid HIF device or ops");
		return -EINVAL;
	}
	if (NRC_PARAM_FLASH_FW(hdev)) {
		return nrc_nw_start_fusing();
	} else {
		return nrc_nw_start();
	}
}

static struct wim_bd_param *nrc_hal_bd_get_tx_pwr_impl(u8 *cc)
{
	struct nrc_hif_device *hdev = nrc_hal_core_get_hdev();
	return nrc_read_bd_tx_pwr(hdev, cc);
}

/* ===========================================================================
 * HAL Operations Structure
 *
 * Note: WLAN-specific WIM functions (sta_type, scan, key, ampdu, tsf, apf)
 * have been moved to frontend/nrc_wlan/nrc-wim-wlan.c.
 * They use core WIM primitives directly (wim_alloc_skb, wim_skb_add_tlv,
 * wim_send, wim_send_sync).
 * =========================================================================== */

static struct nrc_hal_ops default_hal_ops = {
	.nw_start = nrc_hal_nw_start_impl,
	.nw_stop = nrc_nw_stop,
	.xmit_wlan_frame = nrc_xmit_wlan_frame,
	.xmit_mcp_frame = nrc_xmit_mcp_frame,
	.xmit_injected_frame = nrc_xmit_injected_frame,
	/* Core WIM utility functions */
	.wim_send_sync = nrc_wim_send_sync,
	.wim_send_cmd_sync = nrc_wim_send_cmd_sync,
	.wim_send = nrc_wim_send,
	.wim_send_cmd = nrc_wim_send_cmd,
	.wim_alloc_skb = nrc_wim_alloc_skb,
	.wim_alloc_skb_vif = nrc_wim_alloc_skb_vif,
	.wim_skb_add_tlv = nrc_wim_skb_add_tlv,
	/* BD (Board Data) operations */
	.bd_get_tx_pwr = nrc_hal_bd_get_tx_pwr_impl,
	/* TX operations */
	.tx_cleanup_queues = nrc_tx_cleanup_queues,
	/* Power Save Operations - HAL Master */
	.ps_request_sleep = nrc_hal_ps_request_sleep,
	.ps_request_wake = nrc_hal_ps_request_wake,
	.ps_request_tx_wake = nrc_hal_ps_request_tx_wake,
	.ps_sleep_allowed = nrc_hal_ps_sleep_allowed,
	.ps_hold_awake = nrc_hal_ps_hold_awake,
	.ps_release_awake = nrc_hal_ps_release_awake,
	.ps_twt_enable = nrc_hal_ps_twt_enable,
	.tx_has_pending = nrc_hal_tx_has_pending,
	.tx_flush = nrc_hal_tx_flush,
};

/**
 * nrc_hal_get_default_ops - Get default HAL operations structure
 *
 * Return: the default HAL operations.
 */
struct nrc_hal_ops *nrc_hal_get_default_ops(void)
{
	return &default_hal_ops;
}
