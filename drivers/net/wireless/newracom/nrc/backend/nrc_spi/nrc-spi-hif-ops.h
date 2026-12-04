/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC SPI HIF Operations Header
 * Hardware Interface Function Prototypes and Operations Structure for SPI Backend
 */

#ifndef _NRC_SPI_HIF_OPS_H_
#define _NRC_SPI_HIF_OPS_H_

/* Common directory headers */
#include "nrc-hif.h"

/* ===========================================================================
 * Internal SPI Module Function Prototypes
 * ===========================================================================
 * These functions are used across SPI module files (nrc-spi-hif-ops.c and
 * nrc-hif-cspi.c) but are NOT part of the HIF ops structure.
 * =========================================================================== */

/*
 * Context rules for SPI reset functions
 * ======================================
 *
 * Two layers of reset are provided, each with strict context requirements:
 *
 * [1] nrc_spi_hif_reset_rx()   — PROCESS CONTEXT ONLY
 *
 *     Full reset: resets local slot counters to canonical initial values,
 *     disables the host IRQ (disable_irq), and sends a HIF reset WIM
 *     to firmware to synchronize FW-side state.
 *
 *     MUST be called from process context only (e.g., nrc_spi_rx_thread kthread).
 *     MUST NOT be called from the threaded IRQ handler (nrc_spi_irq path):
 *       disable_irq() calls synchronize_irq() internally, which waits for
 *       the IRQ thread to finish — the IRQ thread IS the caller → self-deadlock.
 *
 * [2] nrc_spi_reset_slot_tx() / nrc_spi_reset_slot_rx()  — IRQ-THREAD SAFE
 *
 *     Lightweight reset: only corrects local host-side slot counters to
 *     canonical initial values. No IRQ control, no WIM command, no sleeping.
 *     Safe to call from the threaded IRQ handler (nrc_spi_irq → nrc_spi_update_status).
 *
 * Rule: nrc_spi_update_status() (IRQ thread) must use nrc_spi_reset_slot_tx/rx().
 *       spi_rx_data() and other kthread/process callers use nrc_spi_hif_reset_rx().
 */

/* Full reset — process context only (see context rules above) */
void nrc_spi_hif_reset_rx(struct nrc_hif_device *hdev);

/* Slot-only reset — IRQ-thread safe (see context rules above) */
void nrc_spi_reset_slot_tx(struct nrc_hif_device *hdev);
void nrc_spi_reset_slot_rx(struct nrc_hif_device *hdev);

/* Thread control function */
int nrc_spi_hif_rx_thread_resume(struct nrc_hif_device *hdev);

/* Target reset through the backend's own device (no HAL reference) */
void nrc_spi_reset_device(void);

/* ===========================================================================
 * HIF Operations Structure
 * ===========================================================================
 *
 * HIF operation functions are implemented as static functions in
 * nrc-spi-hif-ops.c and accessed only through the spi_ops structure.
 * =========================================================================== */

/**
 * nrc_spi_get_hif_ops - Get SPI HIF operations structure
 *
 * Returns: Pointer to SPI HIF operations structure for HAL registration
 */
struct nrc_hif_ops *nrc_spi_get_hif_ops(void);

#endif /* _NRC_SPI_HIF_OPS_H_ */
