// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * Registration of a module built from several layers (assembly/layers.mk):
 * NRC_ASSEMBLY_LAYERS 2 is nrc_spi.ko with the SPI backend and the HAL core,
 * 1 is nrc.ko with every layer (and the WLAN extension when it is built). It
 * takes the place of the linked layers' *-module.c: one debug state and one
 * set of module information, and the layer entry points called in order,
 * unwound in reverse.
 */

#include <linux/module.h>

#include "nrc-build-config.h"
#include "nrc-debug-common.h"
#include "nrc-layers.h"
#include "nrc-module-debug-params.h"

#if NRC_ASSEMBLY_LAYERS == 1
/*
 * The WLAN extension and the MCP frontend started: like nrc_wlan_ext.ko and
 * nrc-mcp.ko beside a 3-module set, they are optional, so the radio runs
 * without one that fails
 */
static bool nrc_assembly_ext;
static bool nrc_assembly_mcp;
#endif

static int __init nrc_assembly_init(void)
{
	int ret;

	ret = nrc_cspi_init();
	if (ret)
		return ret;
	ret = nrc_core_init();
	if (ret)
		goto spi_exit;
#if NRC_ASSEMBLY_LAYERS == 1
	ret = nrc_wlan_init();
	if (ret)
		goto core_exit;
	ret = nrc_wlan_ext_init();
	if (ret)
		WRN("WLAN extension not started (%d), the radio runs without it", ret);
	nrc_assembly_ext = !ret;
	ret = nrc_mcp_init();
	if (ret)
		WRN("MCP frontend not started (%d), the radio runs without it", ret);
	nrc_assembly_mcp = !ret;
#endif
	return 0;

#if NRC_ASSEMBLY_LAYERS == 1
core_exit:
	nrc_core_exit();
#endif
spi_exit:
	nrc_cspi_exit();
	return ret;
}

static void __exit nrc_assembly_exit(void)
{
#if NRC_ASSEMBLY_LAYERS == 1
	if (nrc_assembly_mcp)
		nrc_mcp_exit();
	if (nrc_assembly_ext)
		nrc_wlan_ext_exit();
	nrc_wlan_exit();
#endif
	nrc_core_exit();
	nrc_cspi_exit();
}

module_init(nrc_assembly_init);
module_exit(nrc_assembly_exit);

MODULE_AUTHOR("Newracom, Inc.");
MODULE_LICENSE("Dual BSD/GPL");
#if NRC_ASSEMBLY_LAYERS == 1
MODULE_DESCRIPTION("Newracom NRC7394 driver (all layers)");
#else
MODULE_DESCRIPTION("Newracom NRC7394 SPI backend and HAL core");
#endif
