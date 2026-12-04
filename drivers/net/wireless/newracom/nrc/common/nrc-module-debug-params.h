/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * Definition of a module's debug state: the debug level and mask variables
 * and their module parameters. Only a module's registration file (*-module.c,
 * assembly/nrc-assembly.c) includes it, exactly once per module. It has no
 * include guard on purpose: a second include in one file fails to compile and
 * one in a second file of the module fails to link.
 */

#include <linux/moduleparam.h>

#include "nrc-debug-common.h"

int nrc_debug_level = DEFAULT_NRC_DBG_LEVEL;
module_param_named(debug_level, nrc_debug_level, int, 0600);
MODULE_PARM_DESC(debug_level, "Debug level (0=ERR, 1=WARN, 2=INFO, 3=DBG, 4=VBS)");

unsigned long nrc_debug_mask = DEFAULT_NRC_DBG_MASK;
module_param_named(debug_mask, nrc_debug_mask, ulong, 0600);
MODULE_PARM_DESC(debug_mask, "Debug category mask (BASIC=0x1, HIF=0x2, WIM=0x4, TX=0x8, RX=0x10, MAC=0x20, CAPI=0x40, PS=0x80, STATS=0x100, STATE=0x200, BD=0x400, FW=0x800, AMPDU=0x1000, CREDIT=0x2000, SLOT=0x4000, BUS=0x8000, ALL=0xFFFFFFFF)");
