/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * Build configuration shared by all layers: kernel version compatibility.
 * The NRC_* names below follow the kernel built against and are not
 * Kconfig options; Kconfig options are the CONFIG_NRC7394_* symbols.
 */

#ifndef _NRC_BUILD_CONFIG_H_
#define _NRC_BUILD_CONFIG_H_

#include <linux/version.h>
#include <linux/timer.h>

/*
 * Kernel 6.0+ API changes
 * refer https://lore.kernel.org/all/20220713114425.fa593e78de9a.I67a99fcbfcac0cefb4dcbb85e8b7d719b16d8a7c@changeid/
 */
#if KERNEL_VERSION(6, 0, 0) <= LINUX_VERSION_CODE
#define NRC_USE_VIF_CFG
#define NRC_USE_LINK_ID
#endif

#if KERNEL_VERSION(5, 19, 2) <= LINUX_VERSION_CODE
#define NRC_USE_BSS_CHAN_CONF
#endif

/*
 * Kernel 6.17+ API changes: ieee80211_ops config(), set_rts_threshold() and
 * set_frag_threshold() take an additional radio_idx argument.
 */
#if KERNEL_VERSION(6, 17, 0) <= LINUX_VERSION_CODE
#define NRC_USE_RADIO_IDX
#endif

#if KERNEL_VERSION(5, 19, 0) <= LINUX_VERSION_CODE
#define NRC_SUPPORT_LINK_STA
#endif

#if KERNEL_VERSION(6, 2, 0) <= LINUX_VERSION_CODE
#define NRC_SUPPORT_AMPDU_TX_DELAY_ADDBA
#endif

/*
 * 5.16 removed spi_busnum_to_master(): from 5.16 the SPI device comes from
 * the DT; older kernels let the driver create it with spi_new_device().
 */
#if KERNEL_VERSION(5, 16, 0) <= LINUX_VERSION_CODE
#define NRC_SPI_USE_DT
#endif

#if KERNEL_VERSION(6, 2, 0) <= LINUX_VERSION_CODE
#define NRC_SUPPORT_SPLIT_OPS_NETLINK
#endif

/*
 * Kernel API compatibility for the supported kernels (5.10 and later).
 *
 * The legacy timer helpers were renamed upstream and the old names removed:
 *   6.15: del_timer() / del_timer_sync() -> timer_delete() / timer_delete_sync()
 *   6.16: try_to_del_timer_sync()        -> timer_delete_sync_try()
 *   6.16: from_timer()                   -> timer_container_of()
 * The macros map the old spelling onto the new one; every definition is
 * guarded so a kernel that still provides the old name is left untouched.
 */
#if KERNEL_VERSION(6, 15, 0) <= LINUX_VERSION_CODE
#ifndef del_timer
#define del_timer(t)			timer_delete(t)
#endif
#ifndef del_timer_sync
#define del_timer_sync(t)		timer_delete_sync(t)
#endif
#endif /* >= 6.15 */

#if KERNEL_VERSION(6, 16, 0) <= LINUX_VERSION_CODE
#ifndef try_to_del_timer_sync
#define try_to_del_timer_sync(t)	timer_delete_sync_try(t)
#endif
#ifndef from_timer
#define from_timer(var, callback_timer, timer_fieldname) \
	timer_container_of(var, callback_timer, timer_fieldname)
#endif
#endif /* >= 6.16 */

/*
 * Chip select of an SPI device: 6.3 added spi_get_chipselect() and later
 * kernels turned spi->chip_select into an array, so the field is read
 * directly only before 6.3. A driver-own name keeps a stable kernel that
 * backports spi_get_chipselect() building.
 */
#if KERNEL_VERSION(6, 3, 0) <= LINUX_VERSION_CODE
#define NRC_SPI_CS(spi)		spi_get_chipselect(spi, 0)
#else
#define NRC_SPI_CS(spi)		((spi)->chip_select)
#endif

/*
 * Generic netlink operation policy. From 6.1 each operation names its
 * attribute policy; before 6.1 the operations rely on the family policy
 * and skip strict validation.
 */
#if KERNEL_VERSION(6, 1, 0) <= LINUX_VERSION_CODE
#define NRC_GENL_OP_POLICY(p)		.policy = (p)
#define NRC_GENL_OP_POLICY_NOSTRICT(p)	.policy = (p), \
	.validate = GENL_DONT_VALIDATE_STRICT | GENL_DONT_VALIDATE_DUMP
#else
#define NRC_GENL_OP_POLICY(p) \
	.validate = GENL_DONT_VALIDATE_STRICT | GENL_DONT_VALIDATE_DUMP
#define NRC_GENL_OP_POLICY_NOSTRICT(p)	NRC_GENL_OP_POLICY(p)
#endif

#endif
