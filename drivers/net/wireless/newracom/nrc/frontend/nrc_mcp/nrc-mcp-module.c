// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * nrc-mcp module registration: the layer's entry points, its debug state and
 * module information. A build that links several layers into one module
 * links its own registration instead of this file.
 */

#include <linux/module.h>

#include "nrc-build-config.h"
#include "nrc-debug-common.h"
#include "nrc-layers.h"
#include "nrc-module-debug-params.h"
#include "nrc-mcp-params.h"

/* Firmware and board data; one module holding both frontends takes them from WLAN */
module_param_named(fw_name, nrc_mcp_fw_name, charp, 0444);
MODULE_PARM_DESC(fw_name, "Firmware file name");

module_param_named(bd_name, nrc_mcp_bd_name, charp, 0600);
MODULE_PARM_DESC(bd_name, "Board Data file name");

/* module_init() aliases a function of this file */
static int __init nrc_mcp_mod_init(void)
{
	return nrc_mcp_init();
}

static void __exit nrc_mcp_mod_exit(void)
{
	nrc_mcp_exit();
}

module_init(nrc_mcp_mod_init);
module_exit(nrc_mcp_mod_exit);

MODULE_AUTHOR("Newracom, Inc.");
MODULE_LICENSE("Dual BSD/GPL");
MODULE_DESCRIPTION("Newracom MCP driver");
