/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC Debug Interface - Unified debug macros for all modules
 */

#ifndef _NRC_DEBUG_COMMON_H_
#define _NRC_DEBUG_COMMON_H_

/* Linux kernel headers */
#include <linux/bitops.h>
#include <linux/device.h>
#include <linux/kernel.h>

/* Forward declarations */
struct hif;

/* Debug level enum - priority order from highest to lowest */
enum NRC_DEBUG_LEVEL {
	NRC_DBG_LEVEL_ERR = 0, /* Error messages - always shown */
	NRC_DBG_LEVEL_WARN = 1, /* Warning messages */
	NRC_DBG_LEVEL_INFO = 2, /* Information messages */
	NRC_DBG_LEVEL_DBG = 3, /* Debug messages - only in DEBUG builds */
	NRC_DBG_LEVEL_VBS = 4, /* Verbose/trace messages - very high frequency paths */
	NRC_DBG_LEVEL_MAX
};

/* Default debug level: INFO in production, DBG with CONFIG_NRC7394_DEBUG */
#if IS_ENABLED(CONFIG_NRC7394_DEBUG)
#define DEFAULT_NRC_DBG_LEVEL NRC_DBG_LEVEL_DBG
#else
#define DEFAULT_NRC_DBG_LEVEL NRC_DBG_LEVEL_INFO
#endif

/* Common debug masks for all modules - category filtering */
enum NRC_DEBUG_MASK {
	NRC_DBG_BASIC = 0,
	NRC_DBG_HIF = 1,
	NRC_DBG_WIM = 2,
	NRC_DBG_TX = 3,
	NRC_DBG_RX = 4,
	NRC_DBG_MAC = 5,
	NRC_DBG_CAPI = 6,
	NRC_DBG_PS = 7,
	NRC_DBG_STATS = 8,
	NRC_DBG_STATE = 9,
	NRC_DBG_BD = 10,
	NRC_DBG_FW = 11,
	NRC_DBG_AMPDU = 12,
	NRC_DBG_CREDIT = 13,
	NRC_DBG_SLOT = 14,
	NRC_DBG_BUS = 15,
};

#define NRC_DBG_MASK_ANY (0xFFFFFFFF)
#define DEFAULT_NRC_DBG_MASK_ALL (NRC_DBG_MASK_ANY)
#define DEFAULT_NRC_DBG_MASK (BIT(NRC_DBG_BASIC) | BIT(NRC_DBG_STATE))

/* Category name mapping - must match enum NRC_DEBUG_MASK order */
static const char *const nrc_debug_category_names[] = {
	[NRC_DBG_BASIC] = "Dbg",   [NRC_DBG_HIF] = "Hif",
	[NRC_DBG_WIM] = "Wim",	   [NRC_DBG_TX] = "Tx",
	[NRC_DBG_RX] = "Rx",	   [NRC_DBG_MAC] = "Mac",
	[NRC_DBG_CAPI] = "Capi",   [NRC_DBG_PS] = "Ps",
	[NRC_DBG_STATS] = "Stats", [NRC_DBG_STATE] = "State",
	[NRC_DBG_BD] = "Bd",	   [NRC_DBG_FW] = "Fw",
	[NRC_DBG_AMPDU] = "Ampdu", [NRC_DBG_CREDIT] = "Credit",
	[NRC_DBG_SLOT] = "Slot",   [NRC_DBG_BUS] = "Bus",
};

/* Category token to bitmask converter helper */
#define CAT(c) BIT(NRC_DBG_##c)

/* Optimized debug macros - filter at call site to avoid function overhead */
#define DBG(masks, fmt, ...)                                               \
	do {                                                               \
		if (unlikely(nrc_debug_level >= NRC_DBG_LEVEL_DBG &&           \
			     ((masks) & nrc_debug_mask)))                      \
			nrc_dbg_level_multi(NRC_DBG_LEVEL_DBG, masks, fmt, \
					    ##__VA_ARGS__);                \
	} while (0)

/* Verbose/trace macro - very high frequency paths */
#define VBS(masks, fmt, ...)                                               \
	do {                                                               \
		if (unlikely(nrc_debug_level >= NRC_DBG_LEVEL_VBS &&           \
			     ((masks) & nrc_debug_mask)))                      \
			nrc_dbg_level_multi(NRC_DBG_LEVEL_VBS, masks, fmt, \
					    ##__VA_ARGS__);                \
	} while (0)

/* Level-based debug macros with category prefix */
/* DBG level macros - detailed debug information (only in DEBUG builds) */
/* Category prefix is automatically added by nrc_dbg_level_multi */
#define DBG_HIF(fmt, ...) DBG(CAT(HIF), fmt, ##__VA_ARGS__)
#define DBG_WIM(fmt, ...) DBG(CAT(WIM), fmt, ##__VA_ARGS__)
#define DBG_TX(fmt, ...) DBG(CAT(TX), fmt, ##__VA_ARGS__)
#define DBG_RX(fmt, ...) DBG(CAT(RX), fmt, ##__VA_ARGS__)
#define DBG_MAC(fmt, ...) DBG(CAT(MAC), fmt, ##__VA_ARGS__)
#define DBG_CAPI(fmt, ...) DBG(CAT(CAPI), fmt, ##__VA_ARGS__)
#define DBG_PS(fmt, ...) DBG(CAT(PS), fmt, ##__VA_ARGS__)
#define DBG_STATS(fmt, ...) DBG(CAT(STATS), fmt, ##__VA_ARGS__)
#define DBG_STATE(fmt, ...) DBG(CAT(STATE), fmt, ##__VA_ARGS__)
#define DBG_BD(fmt, ...) DBG(CAT(BD), fmt, ##__VA_ARGS__)
#define DBG_FW(fmt, ...) DBG(CAT(FW), fmt, ##__VA_ARGS__)
#define DBG_AMPDU(fmt, ...) DBG(CAT(AMPDU), fmt, ##__VA_ARGS__)
#define DBG_CREDIT(fmt, ...) DBG(CAT(CREDIT), fmt, ##__VA_ARGS__)
#define DBG_SLOT(fmt, ...) DBG(CAT(SLOT), fmt, ##__VA_ARGS__)
#define DBG_BUS(fmt, ...) DBG(CAT(BUS), fmt, ##__VA_ARGS__)

/* VBS level macros - verbose/trace for very high frequency paths (level 4) */
#define VBS_HIF(fmt, ...) VBS(CAT(HIF), fmt, ##__VA_ARGS__)
#define VBS_WIM(fmt, ...) VBS(CAT(WIM), fmt, ##__VA_ARGS__)
#define VBS_TX(fmt, ...) VBS(CAT(TX), fmt, ##__VA_ARGS__)
#define VBS_RX(fmt, ...) VBS(CAT(RX), fmt, ##__VA_ARGS__)
#define VBS_MAC(fmt, ...) VBS(CAT(MAC), fmt, ##__VA_ARGS__)
#define VBS_CAPI(fmt, ...) VBS(CAT(CAPI), fmt, ##__VA_ARGS__)
#define VBS_PS(fmt, ...) VBS(CAT(PS), fmt, ##__VA_ARGS__)
#define VBS_STATS(fmt, ...) VBS(CAT(STATS), fmt, ##__VA_ARGS__)
#define VBS_STATE(fmt, ...) VBS(CAT(STATE), fmt, ##__VA_ARGS__)
#define VBS_BD(fmt, ...) VBS(CAT(BD), fmt, ##__VA_ARGS__)
#define VBS_FW(fmt, ...) VBS(CAT(FW), fmt, ##__VA_ARGS__)
#define VBS_AMPDU(fmt, ...) VBS(CAT(AMPDU), fmt, ##__VA_ARGS__)
#define VBS_CREDIT(fmt, ...) VBS(CAT(CREDIT), fmt, ##__VA_ARGS__)
#define VBS_SLOT(fmt, ...) VBS(CAT(SLOT), fmt, ##__VA_ARGS__)
#define VBS_BUS(fmt, ...) VBS(CAT(BUS), fmt, ##__VA_ARGS__)

/* ── Level-based macros (no category tag) ──────────────────────────── */

/* INFO level - informational messages (shown by default) */
#define INFO(fmt, ...)                                                \
	nrc_dbg_level(NRC_DBG_LEVEL_INFO, NRC_DBG_BASIC, "Info " fmt, \
		      ##__VA_ARGS__)

/* WRN level - warning messages with function:line
 * Note: Cannot use 'WARN' - conflicts with kernel's WARN(condition, fmt...)
 * in asm-generic/bug.h
 */
#define WRN(fmt, ...) \
	nrc_dbg_warn("Warning %s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

/* ERR level - error messages with function:line */
#define ERR(fmt, ...) \
	nrc_dbg_err("Error %s:%d " fmt, __func__, __LINE__, ##__VA_ARGS__)

/* ── Category-based macros (adds [Category] tag) ──────────────────── */

#define INFO_CAT(c, fmt, ...)                                                 \
	nrc_dbg_info("Info [%s] " fmt, nrc_debug_category_names[NRC_DBG_##c], \
		     ##__VA_ARGS__)

#define WARN_CAT(c, fmt, ...)                                         \
	nrc_dbg_warn("Warning [%s] %s:%d " fmt,                       \
		     nrc_debug_category_names[NRC_DBG_##c], __func__, \
		     __LINE__, ##__VA_ARGS__)

#define ERR_CAT(c, fmt, ...)                                                   \
	nrc_dbg_err("Error [%s] %s:%d " fmt,                                   \
		    nrc_debug_category_names[NRC_DBG_##c], __func__, __LINE__, \
		    ##__VA_ARGS__)

/* Category-specific info macros - Common categories only */
#define INFO_WIM(fmt, ...) INFO_CAT(WIM, fmt, ##__VA_ARGS__)
#define INFO_HIF(fmt, ...) INFO_CAT(HIF, fmt, ##__VA_ARGS__)
#define INFO_BD(fmt, ...) INFO_CAT(BD, fmt, ##__VA_ARGS__)
#define INFO_FW(fmt, ...) INFO_CAT(FW, fmt, ##__VA_ARGS__)
#define INFO_PS(fmt, ...) INFO_CAT(PS, fmt, ##__VA_ARGS__)
#define INFO_TX(fmt, ...) INFO_CAT(TX, fmt, ##__VA_ARGS__)
#define INFO_RX(fmt, ...) INFO_CAT(RX, fmt, ##__VA_ARGS__)
#define INFO_MAC(fmt, ...) INFO_CAT(MAC, fmt, ##__VA_ARGS__)
#define INFO_CAPI(fmt, ...) INFO_CAT(CAPI, fmt, ##__VA_ARGS__)
#define INFO_STATS(fmt, ...) INFO_CAT(STATS, fmt, ##__VA_ARGS__)
#define INFO_STATE(fmt, ...) INFO_CAT(STATE, fmt, ##__VA_ARGS__)
#define INFO_AMPDU(fmt, ...) INFO_CAT(AMPDU, fmt, ##__VA_ARGS__)
#define INFO_CREDIT(fmt, ...) INFO_CAT(CREDIT, fmt, ##__VA_ARGS__)
#define INFO_SLOT(fmt, ...) INFO_CAT(SLOT, fmt, ##__VA_ARGS__)
#define INFO_BUS(fmt, ...) INFO_CAT(BUS, fmt, ##__VA_ARGS__)

/* Category-specific warning macros - Common categories only */
#define WARN_WIM(fmt, ...) WARN_CAT(WIM, fmt, ##__VA_ARGS__)
#define WARN_HIF(fmt, ...) WARN_CAT(HIF, fmt, ##__VA_ARGS__)
#define WARN_BD(fmt, ...) WARN_CAT(BD, fmt, ##__VA_ARGS__)
#define WARN_FW(fmt, ...) WARN_CAT(FW, fmt, ##__VA_ARGS__)
#define WARN_PS(fmt, ...) WARN_CAT(PS, fmt, ##__VA_ARGS__)
#define WARN_TX(fmt, ...) WARN_CAT(TX, fmt, ##__VA_ARGS__)
#define WARN_RX(fmt, ...) WARN_CAT(RX, fmt, ##__VA_ARGS__)
#define WARN_MAC(fmt, ...) WARN_CAT(MAC, fmt, ##__VA_ARGS__)
#define WARN_CAPI(fmt, ...) WARN_CAT(CAPI, fmt, ##__VA_ARGS__)
#define WARN_STATS(fmt, ...) WARN_CAT(STATS, fmt, ##__VA_ARGS__)
#define WARN_STATE(fmt, ...) WARN_CAT(STATE, fmt, ##__VA_ARGS__)
#define WARN_AMPDU(fmt, ...) WARN_CAT(AMPDU, fmt, ##__VA_ARGS__)
#define WARN_CREDIT(fmt, ...) WARN_CAT(CREDIT, fmt, ##__VA_ARGS__)
#define WARN_SLOT(fmt, ...) WARN_CAT(SLOT, fmt, ##__VA_ARGS__)
#define WARN_BUS(fmt, ...) WARN_CAT(BUS, fmt, ##__VA_ARGS__)

/* Category-specific error macros - Common categories only */
#define ERR_WIM(fmt, ...) ERR_CAT(WIM, fmt, ##__VA_ARGS__)
#define ERR_HIF(fmt, ...) ERR_CAT(HIF, fmt, ##__VA_ARGS__)
#define ERR_BD(fmt, ...) ERR_CAT(BD, fmt, ##__VA_ARGS__)
#define ERR_FW(fmt, ...) ERR_CAT(FW, fmt, ##__VA_ARGS__)
#define ERR_PS(fmt, ...) ERR_CAT(PS, fmt, ##__VA_ARGS__)
#define ERR_TX(fmt, ...) ERR_CAT(TX, fmt, ##__VA_ARGS__)
#define ERR_RX(fmt, ...) ERR_CAT(RX, fmt, ##__VA_ARGS__)
#define ERR_MAC(fmt, ...) ERR_CAT(MAC, fmt, ##__VA_ARGS__)
#define ERR_CAPI(fmt, ...) ERR_CAT(CAPI, fmt, ##__VA_ARGS__)
#define ERR_STATS(fmt, ...) ERR_CAT(STATS, fmt, ##__VA_ARGS__)
#define ERR_STATE(fmt, ...) ERR_CAT(STATE, fmt, ##__VA_ARGS__)
#define ERR_AMPDU(fmt, ...) ERR_CAT(AMPDU, fmt, ##__VA_ARGS__)
#define ERR_CREDIT(fmt, ...) ERR_CAT(CREDIT, fmt, ##__VA_ARGS__)
#define ERR_SLOT(fmt, ...) ERR_CAT(SLOT, fmt, ##__VA_ARGS__)
#define ERR_BUS(fmt, ...) ERR_CAT(BUS, fmt, ##__VA_ARGS__)

/* MAC address formatting macros */
#define MAC2STR(a) (a)[0], (a)[1], (a)[2], (a)[3], (a)[4], (a)[5]
#define MACSTR "%02x:%02x:%02x:%02x:%02x:%02x"

/*
 * Per-layer debug state.
 *
 * Each layer (nrc_spi, nrc_core, nrc_wlan, nrc-mcp) owns its own debug level,
 * category mask and reporting device, exposed as its "debug_level" and
 * "debug_mask" module parameters. The C symbols behind them must be unique
 * per layer so that every layer can be linked into a single image
 * (CONFIG_NRC7394=y). Each layer's Makefile therefore sets NRC_DBG_PREFIX
 * (for example nrc_spi_), and all code refers to the state through the
 * prefix-independent names below. The level and mask are the module's: when
 * layers are linked into one module (assembly/layers.mk), NRC_DBG_MODULE
 * names that module and its layers share them; the device stays the layer's.
 */
#ifndef NRC_DBG_PREFIX
#error "NRC_DBG_PREFIX must be defined by the layer's Makefile"
#endif
#ifndef NRC_DBG_MODULE
#define NRC_DBG_MODULE		NRC_DBG_PREFIX
#endif
#define __NRC_DBG_CAT(a, b)	a##b
#define _NRC_DBG_CAT(a, b)	__NRC_DBG_CAT(a, b)
#define NRC_DBG_SYM(name)	_NRC_DBG_CAT(NRC_DBG_PREFIX, name)

#define nrc_debug_level		_NRC_DBG_CAT(NRC_DBG_MODULE, debug_level)
#define nrc_debug_mask		_NRC_DBG_CAT(NRC_DBG_MODULE, debug_mask)
#define nrc_debug_dev		NRC_DBG_SYM(debug_dev)

extern int nrc_debug_level;
extern unsigned long nrc_debug_mask;
extern struct device *nrc_debug_dev;

/* Core debug functions - inline implementations for common use */
static inline void nrc_dbg_init(struct device *dev)
{
	/* Module parameters (debug_level, debug_mask) are already set during insmod */
	nrc_debug_dev = dev;
}

static inline void nrc_dbg_enable(enum NRC_DEBUG_MASK mk)
{
	set_bit(mk, &nrc_debug_mask);
}

static inline void nrc_dbg_disable(enum NRC_DEBUG_MASK mk)
{
	clear_bit(mk, &nrc_debug_mask);
}

static inline void nrc_dbg_set_level(enum NRC_DEBUG_LEVEL level)
{
	if (level < NRC_DBG_LEVEL_MAX)
		nrc_debug_level = level;
}

static inline enum NRC_DEBUG_LEVEL nrc_dbg_get_level(void)
{
	return nrc_debug_level;
}

static inline void nrc_hal_set_debug_mask(unsigned long mask)
{
	nrc_debug_mask = mask;
}

static inline void nrc_set_debug_mask(unsigned long mask)
{
	nrc_debug_mask = mask;
}

/*
 * Output helpers. The message goes to the device log through %pV (no shared
 * buffer). Errors are not rate-limited; the other levels are.
 */

/* Warning function - shown based on level, no mask check */
static inline __printf(1, 2)
void nrc_dbg_warn(const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (NRC_DBG_LEVEL_WARN > nrc_debug_level)
		return;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	if (nrc_debug_dev)
		dev_warn_ratelimited(nrc_debug_dev, "%pV\n", &vaf);
	else
		pr_warn_ratelimited("%pV\n", &vaf);
	va_end(args);
}

/* Info function - shown based on level, no mask check */
static inline __printf(1, 2)
void nrc_dbg_info(const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (NRC_DBG_LEVEL_INFO > nrc_debug_level)
		return;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	if (nrc_debug_dev)
		dev_info_ratelimited(nrc_debug_dev, "%pV\n", &vaf);
	else
		pr_info_ratelimited("%pV\n", &vaf);
	va_end(args);
}

/* Error function - always shown, not rate-limited */
static inline __printf(1, 2)
void nrc_dbg_err(const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	if (nrc_debug_dev)
		dev_err(nrc_debug_dev, "%pV\n", &vaf);
	else
		pr_err("%pV\n", &vaf);
	va_end(args);
}

/* Main nrc_dbg_level function - with level and category filtering */
static inline __printf(3, 4)
void nrc_dbg_level(enum NRC_DEBUG_LEVEL level, enum NRC_DEBUG_MASK mk,
		   const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (unlikely(level > nrc_debug_level || !(BIT(mk) & nrc_debug_mask)))
		return;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	if (nrc_debug_dev)
		dev_info_ratelimited(nrc_debug_dev, "%pV\n", &vaf);
	else
		pr_info_ratelimited("%pV\n", &vaf);
	va_end(args);
}

/* Multi-mask debug function - prefixes the names of all categories in masks */
static inline __printf(3, 4)
void nrc_dbg_level_multi(enum NRC_DEBUG_LEVEL level, unsigned long masks,
			 const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;
	char prefix[64] = "";
	int i, pos = 0;

	if (unlikely(level > nrc_debug_level || !(masks & nrc_debug_mask)))
		return;

	for (i = 0; i < ARRAY_SIZE(nrc_debug_category_names); i++)
		if (masks & BIT(i))
			pos += scnprintf(prefix + pos, sizeof(prefix) - pos,
					 "%s%s", pos ? "/" : "",
					 nrc_debug_category_names[i]);

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	if (nrc_debug_dev)
		dev_info_ratelimited(nrc_debug_dev, "%s%s%pV\n", prefix,
				     pos ? " " : "", &vaf);
	else
		pr_info_ratelimited("%s%s%pV\n", prefix, pos ? " " : "", &vaf);
	va_end(args);
}

/* Loopback debug */
struct lb_time_info {
	int _i;
	s64 _txt;
	s64 _rxt;
};

/* All debug variables are now in struct nrc_debug - access via nw->debug->variable */

enum LOOPBACK_MODE {
	LOOPBACK_MODE_ROUNDTRIP,
	LOOPBACK_MODE_TX_ONLY,
	LOOPBACK_MODE_RX_ONLY,
	LOOPBACK_MODE_MAX
};

/* VALIDATE_HIF_HEADER macro is defined in nrc-hif.h (requires struct hif, HIF_TYPE_MAX) */

#endif /* _NRC_DEBUG_COMMON_H_ */
