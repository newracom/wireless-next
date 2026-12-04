// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * nrc_core module registration: the layer's entry points, its debug state and
 * module information. A build that links several layers into one module
 * links its own registration instead of this file.
 */

#include <linux/module.h>

#include "nrc-build-config.h"
#include "nrc-debug-common.h"
#include "nrc-layers.h"
#include "nrc-module-debug-params.h"

/* module_init() aliases a function of this file */
static int __init nrc_core_mod_init(void)
{
	return nrc_core_init();
}

static void __exit nrc_core_mod_exit(void)
{
	nrc_core_exit();
}

module_init(nrc_core_mod_init);
module_exit(nrc_core_mod_exit);

MODULE_DESCRIPTION("Newracom NRC Core HAL Driver");
MODULE_AUTHOR("Newracom, Inc.");
MODULE_LICENSE("Dual BSD/GPL");
