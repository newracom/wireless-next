/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC Debug Header - HAL Core debug interface
 */

#ifndef _NRC_DEBUG_H_
#define _NRC_DEBUG_H_

#include <linux/skbuff.h>

/* Common debug macros and definitions */
#include "nrc-debug-common.h"

/* HAL layer aliases */
#ifndef ERR_HAL
#define ERR_HAL(fmt, ...) ERR(fmt, ##__VA_ARGS__)
#endif
#ifndef WARN_HAL
#define WARN_HAL(fmt, ...) WRN(fmt, ##__VA_ARGS__)
#endif
#ifndef INFO_HAL
#define INFO_HAL(fmt, ...) INFO(fmt, ##__VA_ARGS__)
#endif
#ifndef DBG_HAL
#define DBG_HAL(fmt, ...) DBG(CAT(BASIC), fmt, ##__VA_ARGS__)
#endif
#ifndef VBS_HAL
#define VBS_HAL(fmt, ...) VBS(CAT(BASIC), fmt, ##__VA_ARGS__)
#endif


/* HAL Core debug macros:
 * Messages carry the SPI device prefix; ERR/WARN add function:line.
 * Use generic INFO/WARN/ERR from nrc-debug-common.h directly.
 * Category macros (INFO_HIF, ERR_WIM, etc.) are available for subsystem context.
 */

struct nrc_hif_device;
struct nrc_debug;

/* Core Debugfs Functions
 *
 * Core module provides centralized debugfs at nrc/<dev>/core/
 * with the following entries (shared by all frontends):
 *
 * Common entries:
 *   - nrc_credit: TX credit queue status monitoring
 *   - nrc_debug: Debug message mask control
 *   - nrc_cspi: SPI interface status testing
 *   - nrc_hif: HIF loopback test (frame transmission test)
 *   - nrc_reset: Device hardware reset trigger
 *   - nrc_restart: Network stack restart trigger
 *
 * Hardware device (hdev) entries:
 *   - skb_stats: SKB memory statistics (RX/TX allocation/free/leak by type)
 */
void nrc_core_init_debugfs(struct nrc_hif_device *hdev);
void nrc_core_exit_debugfs(void);
struct nrc_debug *nrc_debug_alloc(void);
void nrc_debug_free(struct nrc_debug *debug);

/* WIM Debug Functions */
const char *nrc_wim_cmd_str(int cmd);
const char *nrc_wim_event_str(int event);
void nrc_dump_wim(struct sk_buff *skb);

/* Inputs the HAL dropped or rejected, per reason (debugfs core/rx_drops).
 * Module-global: counts across all devices and persists until module unload. */
struct nrc_hal_drop_stats {
	atomic_t wim_trunc;	/* WIM message shorter than struct wim */
	atomic_t credit_short;	/* credit report shorter than its body */
	atomic_t wim_tlv_drop;	/* FW response rejected (TLV or length) */
	atomic_t fw_ready_bad;	/* FW READY event rejected */
	atomic_t bd_bad;	/* board data rejected */
};
extern struct nrc_hal_drop_stats nrc_hal_drops;
#define NRC_HAL_DROP_INC(f) atomic_inc(&nrc_hal_drops.f)

#endif /* _NRC_DEBUG_H_ */
