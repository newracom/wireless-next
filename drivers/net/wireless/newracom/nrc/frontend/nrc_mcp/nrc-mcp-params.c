// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC MCP Module Parameters
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/slab.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "mcp.h"
#include "nrc-build-config.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-vendor.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Local module headers */
#include "nrc-log.h"
#include "nrc-mcp-init.h"
#include "nrc-mcp-params.h"

/*
 * Module parameters fw_name and bd_name (nrc-mcp-module.c); NULL when not given
 * (always in LAYERS=1, where nrc.ko has one fw_name and bd_name)
 */
char *nrc_mcp_fw_name;
char *nrc_mcp_bd_name;

static bool mcp_priority;
module_param(mcp_priority, bool, 0644);
MODULE_PARM_DESC(
	mcp_priority,
	"Enable MCP priority: suspend WLAN TX when MCP is transmitting (default: false)");

/* ===========================================================================
 * Parameter Synchronization Functions
 * =========================================================================== */

/**
 * nrc_mcp_sync_params - Synchronize MCP parameters to mcp_priv structure
 * @mcp: MCP device structure
 *
 * This function copies MCP module parameters to the mcp_priv params structure
 * for organized access by MCP layer. Allocates memory for strings to avoid
 * dangling pointers when module is unloaded.
 */
void nrc_mcp_sync_params(struct mcp_priv *mcp)
{
	struct nrc_params *params;
	bool fw_set = false;

	if (!mcp || !mcp->params) {
		ERR("Invalid mcp structure for parameter synchronization");
		return;
	}
	params = mcp->params;

	/* Set fw_name only if not already set by first frontend */
	if (!params->fw_name) {
		params->fw_name = kstrdup(nrc_mcp_fw_name ?: NRC_DEFAULT_FW_NAME, GFP_KERNEL);
		if (!params->fw_name) {
			ERR("Failed to allocate memory for fw_name");
			return;
		}
		fw_set = true;
	} else if (nrc_mcp_fw_name && strcmp(nrc_mcp_fw_name, params->fw_name) != 0) {
		WRN(
			"MCP fw_name ('%s') differs from first frontend ('%s') - using first frontend's FW",
			nrc_mcp_fw_name, params->fw_name);
	}

	/* Set bd_name only if not already set by first frontend */
	if (!params->bd_name) {
		params->bd_name = kstrdup(nrc_mcp_bd_name ?: NRC_DEFAULT_BD_NAME, GFP_KERNEL);
		if (!params->bd_name) {
			ERR("Failed to allocate memory for bd_name");
			/* Undo the fw_name set here, not the first frontend's */
			if (fw_set) {
				kfree(params->fw_name);
				params->fw_name = NULL;
			}
			return;
		}
	} else if (nrc_mcp_bd_name && strcmp(nrc_mcp_bd_name, params->bd_name) != 0) {
		WRN(
			"MCP bd_name ('%s') differs from first frontend ('%s') - using first frontend's BD",
			nrc_mcp_bd_name, params->bd_name);
	}

	/* MCP priority can be set independently */
	params->mcp_priority = mcp_priority;
}
