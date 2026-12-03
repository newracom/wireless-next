// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/gpio.h>
#include <linux/interrupt.h>
#include <linux/irqreturn.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/pm_wakeup.h>
#include <linux/smp.h>
#include <linux/spi/spi.h>
#include <linux/wait.h>
#include <linux/version.h>

/* Assembly headers - compatibility for different kernel versions */
#if KERNEL_VERSION(6, 12, 0) <= LINUX_VERSION_CODE
#include <linux/unaligned.h>
#else
#include <asm/unaligned.h>
#endif

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-build-config.h"
#include "nrc-hif.h"
#include "nrc-vendor.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-backend-hif-callback.h"
#include "nrc-backend-hif-interface.h"
#include "nrc-wim-types.h"

/* Global SPI private data for module-wide access */
struct nrc_spi_priv *nrc_g_spi_priv;
static DEFINE_SPINLOCK(g_spi_priv_lock);

/* Local module headers */
#include "nrc-hif-cspi.h"
#include "nrc-spi-device.h"
#include "nrc-spi-hif-ops.h"
#include "nrc-spi-params.h"
#include "nrc-spi-gpio.h"
#include "nrc-debug.h"

/* The device should answer SPI now: an error is real, not a sleep race */
static bool spi_dev_awake(struct nrc_spi_priv *priv)
{
	return priv && priv->hdev && !NRC_PS_IS_ASLEEP(priv->hdev) &&
	       !NRC_PS_IS_SLEEPING(priv->hdev);
}

/* SPI transfer failed or not ACKed while the device is awake: count it in
 * hdev->stats.spi_err and log rate-limited. Persistent failures reach
 * recovery through the existing FW-lost check (TX failure, TX slot timeout,
 * WIM timeout), which reports a chip whose sys reg read keeps failing.
 */
#define NRC_SPI_ERR(_priv, fmt, ...)                                       \
	do {                                                               \
		if (spi_dev_awake(_priv))                                  \
			NRC_HIF_STAT_ERR((_priv)->hdev, spi_err, "SPI " fmt, \
					 ##__VA_ARGS__);                   \
	} while (0)

/* IRQ debug macro with multi-category mask for better visibility across contexts */
#define VBS_IRQ(fmt, ...) VBS(CAT(TX) | CAT(RX) | CAT(BUS), fmt, ##__VA_ARGS__)

/* Forward declarations */
static inline void spi_forward_rx_packet(struct nrc_hif_device *hdev,
					 struct sk_buff *skb,
					 const char *caller);

/**
 * spi_check_core_refs - Check if core module references are valid
 * @priv: SPI private data pointer
 * @caller: calling function name for error reporting
 *
 * Returns: true if both nw and hdev are valid, false otherwise
 */
static bool spi_check_core_refs(struct nrc_spi_priv *priv, const char *caller)
{
	if (!priv) {
		ERR("SPI: %s - Invalid priv pointer", caller);
		return false;
	}

	if (!priv->hdev) {
		ERR("%s: Core module hdev is NULL", caller);
		return false;
	}

	return true;
}

/**
 * spi_trigger_hal_event - Trigger HAL layer event
 * @priv: SPI private data
 * @event: event to deliver
 * @caller: calling function name
 */
static void spi_trigger_hal_event(struct nrc_spi_priv *priv,
				  struct nrc_spi_event_data *event,
				  const char *caller)
{
	struct nrc_spi_event_data event_copy;

	if (!spi_check_core_refs(priv, caller)) {
		return;
	}

	/* Make a local copy to ensure event data persists through callback chain */
	event_copy = *event;
	nrc_spi_trigger_event(&event_copy);
}

static bool once;

static u8 crc7(u8 seed, u8 data)
{
	int i;
	const u8 g = 0x89;

	seed ^= data;
	for (i = 0; i < 8; i++) {
		if (seed & 0x80)
			seed ^= g;
		seed <<= 1;
	}
	return seed;
}

static u8 compute_crc7(const u8 *data, ssize_t len)
{
	int i;
	u8 crc = 0;

	for (i = 0; i < len; i++)
		crc = crc7(crc, data[i]);

	return crc >> 1;
}

static inline void spi_set_transfer(struct spi_transfer *xfer, void *tx,
				    void *rx, int len)
{
	xfer->tx_buf = tx;
	xfer->rx_buf = rx;
	xfer->len = len;
}

static int _c_spi_read_regs(struct spi_device *spi, u8 addr, u8 *buf,
			    ssize_t size)
{
	struct spi_transfer xfer[4] = {
		{0},
	};
	u32 cmd, crc, dummy;
	u8 tx[8];
	u8 rx[8];
	ssize_t status;
	int arr_len;
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);

	if (size == 0 || buf == NULL || size > (1024 * 1024)) /* Max 1MB */
		return -EINVAL;

	cmd = C_SPI_READ | C_SPI_ADDR(addr);
	if (size > 1)
		cmd |= C_SPI_BURST | C_SPI_LEN(size);
	else
		cmd |= C_SPI_FIXED | C_SPI_LEN(0);

	put_unaligned_be32(cmd, (u32 *)tx);
	tx[4] = (compute_crc7(tx, 4) << 1) | 0x1;

	spi_set_transfer(&xfer[0], tx, rx, 8);
	spi_set_transfer(&xfer[1], NULL, buf, size);
	spi_set_transfer(&xfer[2], NULL, &crc, sizeof(crc));

	dummy = 0xffffffff;
	if (size > 1)
		spi_set_transfer(&xfer[3], &dummy, NULL, sizeof(dummy));
	else
		spi_set_transfer(&xfer[1], &dummy, NULL, sizeof(dummy));

	arr_len = (size > 1) ? ARRAY_SIZE(xfer) : 2;
	status = spi_sync_transfer(spi, xfer, arr_len);
	if (status < 0) {
		NRC_SPI_ERR(priv, "read failed(%zd) (ps=%s, drv=%s)", status,
			    NRC_PS_STATE_STR(priv->hdev),
			    NRC_DRV_STATE_STR(priv->hdev));
		return status;
	}

	if (rx[7] != C_SPI_ACK) {
		if (spi_dev_awake(priv) && !priv->boot_poll) {
			/* No WARN_ON(): expected during not-ready polling. */
			NRC_HIF_STAT_ERR(priv->hdev, spi_err,
					 "SPI ACK invalid (PS state: %s)",
					 NRC_PS_STATE_STR(priv->hdev));
		}
		/* During sleep polling (SLEEPING state), invalid ACK is expected */
		return -EIO;
	}

	if (size == 1)
		buf[0] = rx[6];
	return 0;
}

static int _c_spi_write_reg(struct spi_device *spi, u8 addr, u8 data)
{
	struct spi_transfer xfer[2] = {
		{0},
	};
	u32 cmd, dummy;
	u8 tx[8];
	u8 rx[8];
	ssize_t status;
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);

	cmd = C_SPI_WRITE | C_SPI_FIXED | C_SPI_ADDR(addr) | C_SPI_WDATA(data);
	put_unaligned_be32(cmd, (u32 *)tx);
	tx[4] = (compute_crc7(tx, 4) << 1) | 0x1;
	spi_set_transfer(&xfer[0], tx, rx, 8);
	dummy = 0xffffffff;
	spi_set_transfer(&xfer[1], &dummy, NULL, sizeof(dummy));

	status = spi_sync_transfer(spi, xfer, 2);
	if (status < 0) {
		NRC_SPI_ERR(priv, "write failed(%zd) (ps=%s, drv=%s)", status,
			    NRC_PS_STATE_STR(priv->hdev),
			    NRC_DRV_STATE_STR(priv->hdev));
		return status;
	}

	/* In case of spi reset, skip a process for confirming spi ack */
	if (C_SPI_WDATA(data) != 0xC8) {
		if (rx[7] != C_SPI_ACK) {
			if (spi_dev_awake(priv)) {
				/*
				 * Both TIM and NonTIM deep sleep wake via 0xDC (FW reload path).
				 * During this transition the device is in ROM mode and will not
				 * respond with a valid SPI ACK. Log as verbose for both modes.
				 */
				if (NRC_PS_IS_DEEPSLEEP(priv->hdev)) {
					VBS_BUS("SPI ACK missing (rx[7]=0x%02x, PS state: %s) - deep sleep wake race",
						rx[7],
						NRC_PS_STATE_STR(priv->hdev));
				} else if (priv->in_rom_mode_recovery) {
					/*
					 * ROM bootloader does not implement SPI write ACK.
					 * Expected during ROM mode recovery (nrc_cspi_enable_irq
					 * handshake attempt): log verbose, not counted in spi_err.
					 * Record the failure so spi_process_device_status can
					 * distinguish a hard WDT crash from a transient race.
					 */
					VBS_BUS("SPI ACK missing (rx[7]=0x%02x) - ROM mode recovery, write not ACKed by bootloader",
						rx[7]);
					priv->rom_mode_write_failed = true;
				} else {
					NRC_HIF_STAT_ERR(priv->hdev, spi_err,
							 "SPI ACK invalid (rx[7]=0x%02x, PS %s)",
							 rx[7],
							 NRC_PS_STATE_STR(priv->hdev));
				}
			}
			return -EIO;
		}
	}

	return 0;
}

static ssize_t _c_spi_read(struct spi_device *spi, u8 *buf, ssize_t size)
{
	struct spi_transfer xfer[4] = {
		{0},
	};
	u32 cmd, crc, dummy;
	u8 tx[8];
	u8 rx[8];
	ssize_t status;
	u8 *aligned_buf = NULL;
	u8 *original_buf = buf;
	u8 *aligned_buf_start = NULL;
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);

	if (size == 0 || buf == NULL || size > (1024 * 1024)) /* Max 1MB */
		return -EINVAL;

	if ((uintptr_t)buf % 4 != 0) {
		/* Check for integer overflow in allocation size */
		if (size > SIZE_MAX - 4) {
			return -EINVAL;
		}

		aligned_buf = (u8 *)kmalloc(
			size + 4,
			GFP_KERNEL); // Allocate memory in kernel space
		if (!aligned_buf) {
			return -ENOMEM;
		}

		// Align the buffer to 4-byte boundary
		aligned_buf_start = (u8 *)(((uintptr_t)aligned_buf + 3) &
					   ~3); // Align to 4-byte boundary
		buf = aligned_buf_start; // Use the aligned buffer for SPI transfer
	}

	cmd = C_SPI_READ | C_SPI_BURST | C_SPI_FIXED;
	cmd |= C_SPI_ADDR(C_SPI_TXQ_WINDOW) | C_SPI_LEN(size);
	put_unaligned_be32(cmd, (u32 *)tx);
	tx[4] = (compute_crc7(tx, 4) << 1) | 0x1;
	tx[5] = 0xff;

	spi_set_transfer(&xfer[0], tx, rx, 8);
	spi_set_transfer(&xfer[1], NULL, buf, size);
	spi_set_transfer(&xfer[2], NULL, &crc, sizeof(crc));

	dummy = 0xffffffff;
	spi_set_transfer(&xfer[3], &dummy, NULL, sizeof(dummy));
	status = spi_sync_transfer(spi, xfer, ARRAY_SIZE(xfer));
	if (status < 0) {
		NRC_SPI_ERR(priv, "read failed(%zd)", status);
		goto error_cleanup;
	}

	if (rx[7] != C_SPI_ACK) {
		NRC_SPI_ERR(priv, "ACK invalid (PS state: %s)",
			    NRC_PS_STATE_STR(priv->hdev));
		status = -EIO;
		goto error_cleanup;
	}

	/* Copy data from aligned buffer back to original buffer if needed */
	if (aligned_buf && aligned_buf_start) {
		memcpy(original_buf, aligned_buf_start, size);
		kfree(aligned_buf);
	}

	return size;

error_cleanup:
	/* Clean up allocated buffer on error */
	if (aligned_buf) {
		kfree(aligned_buf);
	}
	return status;
}

static ssize_t _c_spi_write(struct spi_device *spi, u8 *buf, ssize_t size)
{
	struct spi_transfer xfer[4] = {
		{0},
	};
	u32 cmd, dummy = 0xffffffff;
	u8 tx[8];
	u8 rx[8];
	ssize_t status;
	u8 *aligned_buf = NULL; // Declare aligned buffer pointer
	u8 *aligned_buf_start = NULL;
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);

	if (size == 0 || buf == NULL || size > (1024 * 1024)) /* Max 1MB */
		return -EINVAL;

	if ((uintptr_t)buf % 4 != 0) {
		/* Check for integer overflow in allocation size */
		if (size > SIZE_MAX - 4) {
			return -EINVAL;
		}

		aligned_buf = (u8 *)kmalloc(
			size + 4,
			GFP_KERNEL); // Allocate memory in kernel space
		if (!aligned_buf) {
			return -ENOMEM;
		}

		// Align the buffer to 4-byte boundary
		aligned_buf_start = (u8 *)(((uintptr_t)aligned_buf + 3) &
					   ~3); // Align to 4-byte boundary
		memcpy(aligned_buf_start, buf, size);
		buf = aligned_buf_start; // Use the aligned buffer for SPI transfer
	}

	cmd = C_SPI_WRITE | C_SPI_BURST | C_SPI_FIXED;
	cmd |= C_SPI_ADDR(C_SPI_RXQ_WINDOW) | C_SPI_LEN(size);
	put_unaligned_be32(cmd, (u32 *)tx);
	tx[4] = (compute_crc7(tx, 4) << 1) | 0x1;
	tx[5] = 0xff;

	spi_set_transfer(&xfer[0], tx, rx, 8);
	spi_set_transfer(&xfer[1], buf, NULL, size);
	spi_set_transfer(&xfer[2], &dummy, NULL, sizeof(dummy));
	dummy = 0xffffffff;
	spi_set_transfer(&xfer[3], &dummy, NULL, sizeof(dummy));

	status = spi_sync_transfer(spi, xfer, ARRAY_SIZE(xfer));
	if (status < 0) {
		NRC_SPI_ERR(priv, "write failed(%zd)", status);
		goto error_cleanup;
	}

	if (rx[7] != C_SPI_ACK) {
		NRC_SPI_ERR(priv, "ACK invalid (PS state: %s)",
			    NRC_PS_STATE_STR(priv->hdev));
		status = -EIO;
		goto error_cleanup;
	}

	/* Free the aligned buffer if it was allocated */
	if (aligned_buf) {
		kfree(aligned_buf);
	}

	return size;

error_cleanup:
	/* Clean up allocated buffer on error */
	if (aligned_buf) {
		kfree(aligned_buf);
	}
	return status;
}

/* ops structure removed - using direct function calls */

int nrc_cspi_read_regs(struct spi_device *spi, u8 addr, u8 *buf, ssize_t size)
{
	return _c_spi_read_regs(spi, addr, buf, size);
}

static int c_spi_write_reg(struct spi_device *spi, u8 addr, u8 data)
{
	return _c_spi_write_reg(spi, addr, data);
}

ssize_t nrc_cspi_read(struct spi_device *spi, u8 *buf, ssize_t size)
{
	return _c_spi_read(spi, buf, size);
}

ssize_t nrc_cspi_write(struct spi_device *spi, u8 *buf, ssize_t size)
{
	return _c_spi_write(spi, buf, size);
}

/**
 * nrc_cspi_xmit - SPI write for TX data with dummy padding
 * @spi: SPI device
 * @buf: data to send
 * @size: number of data bytes in @buf
 *
 * Unlike nrc_cspi_write(), this function only sends @size bytes of actual data
 * from @buf, then pads the remainder to slot boundary with dummy (0xFF) bytes.
 * This prevents OOB memory access when skb->len < nr_slot * slot_size,
 * which can cause panic on DMA page boundaries.
 *
 * Must NOT be used for FW download (ROM doesn't understand dummy padding).
 *
 * Return: @size on success, negative errno on failure.
 */
ssize_t nrc_cspi_xmit(struct spi_device *spi, u8 *buf, ssize_t size)
{
	struct nrc_spi_priv *priv = dev_get_platdata(&spi->dev);
	struct spi_transfer xfer[5] = {
		{0},
	};
	u32 cmd, dummy = 0xffffffff;
	u8 tx[8];
	u8 rx[8];
	ssize_t status;
	ssize_t slot_size, remained;

	if (size == 0 || buf == NULL)
		return -EINVAL;

	slot_size = priv->hdev->slot[TX_SLOT].size;
	remained = slot_size - (size % slot_size);
	if (remained == slot_size)
		remained = 0;

	cmd = C_SPI_WRITE | C_SPI_BURST | C_SPI_FIXED;
	cmd |= C_SPI_ADDR(C_SPI_RXQ_WINDOW) | C_SPI_LEN(size + remained);
	put_unaligned_be32(cmd, (u32 *)tx);
	tx[4] = (compute_crc7(tx, 4) << 1) | 0x1;
	tx[5] = 0xff;

	spi_set_transfer(&xfer[0], tx, rx, 8);
	spi_set_transfer(&xfer[1], buf, NULL, size);
	spi_set_transfer(&xfer[2], priv->dummy_slot, NULL, remained);
	spi_set_transfer(&xfer[3], &dummy, NULL, sizeof(dummy));
	spi_set_transfer(&xfer[4], &dummy, NULL, sizeof(dummy));

	status = spi_sync_transfer(spi, xfer, ARRAY_SIZE(xfer));
	if (status < 0) {
		NRC_SPI_ERR(priv, "write failed(%zd)", status);
		return status;
	}

	if (rx[7] != C_SPI_ACK) {
		if (spi_dev_awake(priv)) {
			/*
			 * SPI ACK desync is a known behavior during power state transitions
			 * in deep sleep modes (TIM and NonTIM), where the host and target
			 * may briefly lose sync as the target enters or wakes from sleep.
			 * Both modes use the same 0xDC/FW-reload wake path.
			 *
			 * For deep sleep modes (TIM/NonTIM): Log as verbose to avoid console spam.
			 * For other modes: Log as error.
			 */
			if (NRC_PS_IS_DEEPSLEEP(priv->hdev)) {
				VBS_BUS("SPI ACK is invalid (rx[7]=0x%02x, PS state: %s) - deep sleep transition",
					rx[7], NRC_PS_STATE_STR(priv->hdev));
			} else {
				NRC_HIF_STAT_ERR(priv->hdev, spi_err,
						 "SPI ACK invalid (rx[7]=0x%02x, PS %s)",
						 rx[7],
						 NRC_PS_STATE_STR(priv->hdev));
			}
		}
		return -EIO;
	}

	return size;
}

/**
 * spi_rx_skb - fetch a single hif packet from the target
 * @spi: SPI device
 * @priv: SPI private data
 * @hdev: HIF device
 *
 * Return: the received skb, or NULL when nothing was received or on error.
 */
static struct sk_buff *spi_rx_skb(struct spi_device *spi,
				  struct nrc_spi_priv *priv,
				  struct nrc_hif_device *hdev)
{
	struct sk_buff *skb = NULL;
	struct hif *hif;
	int hif_type = -1; /* Initialize to invalid type for error cases */
	ssize_t size;
	u32 nr_slot;
	int ret;
	u32 second_length = 0;
	static uint cnt1 = 0;

	/* Check if core module references are valid */
	if (!spi_check_core_refs(priv, __func__)) {
		ERR("Core module references invalid, abort RX");
		goto fail;
	}

	/* During SLEEP or WAKING, RX thread is parked - abort RX processing */
	if (atomic_read(&priv->rx_thread_parked)) {
		VBS_PS("RX thread parked (ps_state=%s), abort RX",
		       NRC_PS_STATE_STR(hdev));
		goto fail;
	}

	/* Don't call nrc_spi_update_status during WAKING - wait for FW_REQUEST IRQ first */
	if (c_spi_num_slots(hdev, RX_SLOT) == 0 && !NRC_PS_IS_WAKING(hdev))
		nrc_spi_update_status(hdev);

	if (c_spi_num_slots(hdev, RX_SLOT) < hdev->max_slot_num) {
		nrc_spi_enable_data_interrupt(spi, priv, "RX slot available");
	}

	/* Wait until at least one rx slot is non-empty */
	ret = wait_event_interruptible(priv->rx_wait,
				       ((c_spi_num_slots(hdev, RX_SLOT) > 0) ||
					kthread_should_stop() ||
					kthread_should_park()));
	if (ret < 0) {
		ERR("wait_event_interruptible error (%d)", ret);
		goto fail;
	}

	if (kthread_should_stop() || kthread_should_park()) {
		// DBG_HIF("kthread should stop or park");
		goto fail;
	}

	/* During WAKING state, only process FW_READY interrupt, not normal RX */
	if (NRC_PS_IS_WAKING(hdev)) {
		DBG_PS("PS state is WAKING, skip normal RX processing (waiting for FW_READY)");
		goto fail;
	}

	SLOT_SYNC_LOCK();

	if (c_spi_num_slots(hdev, RX_SLOT) > 32) {
		SLOT_SYNC_UNLOCK();
		if (cnt1++ < 10) {
			ERR("RX overflow: slot_count > 32, resetting");
			nrc_spi_hif_reset_rx(hdev);
		}
		/* repeats on every RX thread turn while the overflow lasts */
		dev_err_ratelimited(hdev->dev, "%s: RX slot overflow: h=%d t=%d\n",
				    __func__, hdev->slot[RX_SLOT].head,
				    hdev->slot[RX_SLOT].tail);
		goto fail;
	}
	cnt1 = 0;

	/* Allocate SKB right before reading data */
	skb = dev_alloc_skb(hdev->slot[RX_SLOT].size * hdev->max_slot_num);
	if (!skb) {
		SLOT_SYNC_UNLOCK();
		ERR("Failed to allocate RX SKB");
		goto fail;
	}

	/*
	 * For the first time, the slot should be read entirely
	 * since we cannot know the data size until the hif->len is checked.
	 * And, the current RX_SLOT size is already word aligned(456 bytes).
	 */
	DBG_SLOT("RX TAIL: %d -> %d (HEAD=%d, readable=%d->%d/%d)",
		 hdev->slot[RX_SLOT].tail, hdev->slot[RX_SLOT].tail + 1,
		 hdev->slot[RX_SLOT].head, c_spi_num_slots(hdev, RX_SLOT),
		 c_spi_num_slots(hdev, RX_SLOT) - 1, hdev->slot[RX_SLOT].count);
	hdev->slot[RX_SLOT].tail++;
	size = nrc_cspi_read(spi, skb->data, hdev->slot[RX_SLOT].size);
	SLOT_SYNC_UNLOCK();
	if (size < 0) {
		hdev->slot[RX_SLOT].tail--;
		/* repeats on every RX thread turn while the target does not
		 * answer; c_spi_read() already counted it in spi_err
		 */
		dev_err_ratelimited(hdev->dev,
				    "%s: first slot read failed: ps=%s drv=%s\n",
				    __func__, NRC_PS_STATE_STR(hdev),
				    NRC_DRV_STATE_STR(hdev));
		goto fail;
	}

	/* Calculate how many more slot to read for this hif packet */
	hif = (void *)skb->data;

	if (hif->type >= HIF_TYPE_MAX || hif->len == 0) {
		NRC_HIF_STAT_ERR(hdev, rx_hdr_err,
				 "HIF RX header invalid: type %u len %u (h=%d,t=%d), dropped",
				 hif->type, hif->len, hdev->slot[RX_SLOT].head,
				 hdev->slot[RX_SLOT].tail);
		if (nrc_debug_level >= NRC_DBG_LEVEL_DBG &&
		    (CAT(HIF) & nrc_debug_mask))
			print_hex_dump(KERN_DEBUG, "rxskb ", DUMP_PREFIX_NONE,
				       16, 1, skb->data,
				       hdev->slot[RX_SLOT].size, false);
		nrc_spi_hif_reset_rx(hdev);
		goto fail;
	}
	hif_type = hif->type;
	NRC_SKB_TRACK_ALLOC(hdev, skb, hif_type, true, false);

	nr_slot =
		DIV_ROUND_UP(sizeof(*hif) + hif->len, hdev->slot[RX_SLOT].size);

	/* The target queues at most 32 slots; a longer packet is garbage */
	if (nr_slot > 32 + 1) {
		NRC_HIF_STAT_ERR(hdev, rx_hdr_err,
				 "HIF RX length %u needs %u slots, dropped",
				 hif->len, nr_slot);
		nrc_spi_hif_reset_rx(hdev);
		goto fail;
	}

	if (nr_slot >= hdev->max_slot_num) {
		struct sk_buff *skb2 =
			dev_alloc_skb(hdev->slot[RX_SLOT].size * (nr_slot + 1));

		if (!skb2) {
			ERR("Failed to allocate larger RX SKB (nr_slot=%d)",
			    nr_slot);
			nrc_spi_hif_reset_rx(hdev);
			goto fail;
		}

		/* Track new larger RX SKB allocation (reallocation for larger packet) */
		NRC_SKB_TRACK_ALLOC(hdev, skb2, hif_type, true, false);

		memcpy(skb2->data, skb->data, hdev->slot[RX_SLOT].size);
		NRC_SKB_TRACK_FREE(hdev, skb, hif_type, true, false);
		skb = skb2;
		hif = (void *)skb->data;
	}

	nr_slot--;

	if (nr_slot == 0)
		goto out;

	if (c_spi_num_slots(hdev, RX_SLOT) < nr_slot)
		nrc_spi_update_status(hdev);

	/*
	 * Wait until priv->nr_rx_slot >= nr_slot or 100ms.
	 * If nr_cnt is too large, it could be a hif error.
	 */

	ret = wait_event_interruptible_timeout(
		priv->rx_wait,
		(c_spi_num_slots(hdev, RX_SLOT) >= nr_slot) ||
			kthread_should_stop() || kthread_should_park(),
		msecs_to_jiffies(100));

	if (ret == 0) { /* Timeout */
		ERR_HIF("wait_event_interruptible timeout (nr_slot:%d gap:%d)",
			nr_slot, c_spi_num_slots(hdev, RX_SLOT));
		goto fail;
	}
	if (ret < 0) {
		ERR_HIF("wait_event_interruptible error (%d)", ret);
		goto fail;
	}

	if (kthread_should_stop() || kthread_should_park()) {
		ERR_HIF("kthread should stop or park");
		goto fail;
	}

	DBG_SLOT("RX TAIL: %d -> %d (HEAD=%d, readable=%d->%d/%d)",
		 hdev->slot[RX_SLOT].tail, hdev->slot[RX_SLOT].tail + nr_slot,
		 hdev->slot[RX_SLOT].head, c_spi_num_slots(hdev, RX_SLOT),
		 c_spi_num_slots(hdev, RX_SLOT) - nr_slot,
		 hdev->slot[RX_SLOT].count);
	hdev->slot[RX_SLOT].tail += nr_slot;

	second_length = hif->len + sizeof(*hif) - hdev->slot[RX_SLOT].size;
	/*
	 * If it's necessary to read more data over other slots,
	 * the size to read must be a multiple of 4.
	 * because the HSPI HW stores the data length as a word unit.
	 */
	if (second_length & 0x3) {
		second_length = (second_length + 4) & 0xFFFFFFFC;
	}

	SLOT_SYNC_LOCK();
	if (c_spi_num_slots(hdev, RX_SLOT) > 32) {
		SLOT_SYNC_UNLOCK();
		nrc_spi_hif_reset_rx(hdev);
		ERR_HIF("rxslot:(h=%d,t=%d)", hdev->slot[RX_SLOT].head,
			hdev->slot[RX_SLOT].tail);
		goto fail;
	}
	size = nrc_cspi_read(spi, skb->data + hdev->slot[RX_SLOT].size,
			     second_length);
	SLOT_SYNC_UNLOCK();

	if (size < 0) {
		/* as the first slot read: c_spi_read() counted it in spi_err */
		dev_err_ratelimited(hdev->dev, "%s: second read failed: len=%u\n",
				    __func__, second_length);
		goto fail;
	}

out:

	skb_put(skb, sizeof(*hif) + hif->len);
	return skb;

fail:
	/* count_only=true to suppress NULL SKB warning, but still count error */
	NRC_SKB_TRACK_FREE(hdev, skb, hif_type, true, false);
	return NULL;
}

/* Use this function in other function */
int nrc_spi_read_sys_reg(struct spi_device *spi, struct spi_sys_reg *sys)
{
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);
	int ret;

	ret = nrc_cspi_read_regs(spi, C_SPI_SYS_REG, (void *)sys,
				 sizeof(struct spi_sys_reg));

	if (ret) {
		/* Expected while polling for readiness after a reset. */
		if (!priv || !priv->boot_poll)
			ERR("Fail to nrc_cspi_read_regs");
		return -1;
	}

	sys->chip_id = be16_to_cpu(sys->chip_id);
	sys->modem_id = be32_to_cpu(sys->modem_id);
	sys->sw_id = be32_to_cpu(sys->sw_id);
	sys->board_id = be32_to_cpu(sys->board_id);

	return 0;
}

/*
 * nrc_spi_hif_wait_rom_boot - Bounded poll for target readiness after a reset,
 * instead of a fixed delay. @need_boot also requires the ROM bootloader
 * (sw_id == SW_MAGIC_FOR_BOOT), e.g. before FW download. Return 0/-ETIMEDOUT.
 */
int nrc_spi_hif_wait_rom_boot(struct spi_device *spi, struct spi_sys_reg *sys,
			      unsigned int timeout_ms, bool need_boot)
{
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);
	unsigned long deadline = jiffies + msecs_to_jiffies(timeout_ms);
	int ret = -ETIMEDOUT;

	/* Silence expected read failures while the target comes up. */
	if (priv)
		priv->boot_poll = true;

	/*
	 * Sample readiness before the deadline on every iteration. A do/while
	 * that tests the deadline after the sleep can return -ETIMEDOUT when
	 * the sleep was preempted past it, even though the target had already
	 * become ready in the meantime.
	 */
	for (;;) {
		if (nrc_spi_read_sys_reg(spi, sys) == 0 &&
		    (!need_boot || sys->sw_id == SW_MAGIC_FOR_BOOT)) {
			ret = 0;
			break;
		}

		if (time_after_eq(jiffies, deadline))
			break;

		usleep_range(10000, 12000);
	}

	if (priv)
		priv->boot_poll = false;

	return ret;
}

/*
 * Free the host IRQ (shared by the stop and remove paths). free_irq() masks
 * the line before it syncs, so it won't hang on a re-firing level IRQ the way
 * a bare synchronize_irq() did when the target keeps EIRQ asserted.
 */
void nrc_spi_free_irq(struct nrc_spi_priv *priv)
{
	if (!priv || !priv->spi || priv->spi->irq < 0 || !priv->irq_requested)
		return;

	free_irq(priv->spi->irq, priv->irq_dev_id);
	priv->irq_requested = false;
	priv->irq_dev_id = NULL;
}

/*
 * Stop the rx and polling threads (shared by the stop and remove paths).
 * Both loop until kthread_should_stop(), so the task is still there to stop.
 */
void nrc_spi_stop_threads(struct nrc_spi_priv *priv)
{
	if (priv->polling_kthread) {
		kthread_stop(priv->polling_kthread);
		priv->polling_kthread = NULL;
	}

	/* No unpark first: kthread_stop() sets the stop flag and then unparks,
	 * so a parked rx thread exits without another pass over the chip */
	if (priv->kthread) {
		kthread_stop(priv->kthread);
		priv->kthread = NULL;
	}
}

/* Credit queue management moved to HAL module */

/**
 * spi_forward_rx_packet() - Forward RX packet to HAL layer
 * @hdev: HIF device
 * @skb: Socket buffer containing the packet
 * @caller: Caller function name for debugging
 *
 * Forwards the received packet to HAL layer via callback chain.
 * If core refs are not ready, drops the packet.
 */
static inline void spi_forward_rx_packet(struct nrc_hif_device *hdev,
					 struct sk_buff *skb,
					 const char *caller)
{
	struct nrc_spi_priv *priv = nrc_spi_get_priv();
	struct nrc_spi_event_data rx_event = {.type = NRC_BACKEND_EVT_RX_READY,
					      .data = skb,
					      .data_len = skb->len};

	if (spi_check_core_refs(priv, caller)) {
		spi_trigger_hal_event(priv, &rx_event, caller);
	} else {
		struct hif *hif = (struct hif *)skb->data;

		ERR("[RX] Core refs not ready, dropping packet (%s)", caller);
		/* Error drop: use tracking free to match allocation */
		NRC_SKB_TRACK_FREE(hdev, skb, hif->type, true, false);
	}
}

/**
 * nrc_spi_rx_thread - SPI RX kthread
 * @data: HIF device (struct nrc_hif_device *)
 *
 * Return: 0 when the thread stops.
 */
int nrc_spi_rx_thread(void *data)
{
	struct nrc_hif_device *hdev = data;
	struct nrc_spi_priv *priv = nrc_spi_get_priv();
	struct spi_device *spi = nrc_spi_get_device();
	struct sk_buff *skb;
	struct hif *hif;

	while (!kthread_should_stop()) {
		if (!kthread_should_park()) {
			skb = spi_rx_skb(spi, priv, hdev);
			if (!skb)
				continue;

			hif = (void *)skb->data;
			DBG_RX("SPI HIF type=%s(%u) subtype=%s(%u) len=%u",
			       nrc_hif_type_str(hif->type), hif->type,
			       nrc_hif_subtype_str(hif->type, hif->subtype),
			       hif->subtype, hif->len);

			/* Note: suspend check removed - kthread_should_park() is sufficient
			 * RX thread continues running until kthread_park() is called, so packets
			 * received during suspend flag set should still be forwarded to prevent loss.
			 * The thread will naturally park on next loop iteration.
			 */
			/* Forward packet to HAL via callback chain */
			spi_forward_rx_packet(hdev, skb, __func__);
		} else {
			// DBG_HIF("[RX] nrc_spi_rx_thread parked.");
			atomic_set(&priv->rx_thread_parked, 1);
			kthread_parkme();
			atomic_set(&priv->rx_thread_parked, 0);
			/*
			set_current_state(TASK_INTERRUPTIBLE);
			schedule();
			*/
		}
	}
	return 0;
}

/**
 * spi_eirq_status_str - Convert EIRQ status to text representation
 * @status: EIRQ status value
 * @buf: caller's buffer for the text
 * @size: size of @buf
 *
 * Returns: String representation of EIRQ status bits
 */
static const char *spi_eirq_status_str(u8 status, char *buf, size_t size)
{
	int len = 0;

	/* Build compact string with active bits */
	if (status & EIRQ_STATUS_DEVICE_SLEEP)
		len += scnprintf(buf + len, size - len, "SLEEP ");
	if (status & EIRQ_STATUS_DEVICE_READY)
		len += scnprintf(buf + len, size - len, "READY ");
	if (status & EIRQ_STATUS_RXQUE_EIRQ)
		len += scnprintf(buf + len, size - len, "RX ");
	if (status & EIRQ_STATUS_TXQUE_EIRQ)
		len += scnprintf(buf + len, size - len, "TX ");
	if (status == EIRQ_STATUS_DEVICE_ROM)
		len += scnprintf(buf + len, size - len, "ROM ");

	/* Remove trailing space */
	if (len > 0 && buf[len - 1] == ' ')
		buf[len - 1] = '\0';
	else if (len == 0)
		snprintf(buf, size, "NONE");

	return buf;
}

/**
 * spi_eirq_mode_str - Convert EIRQ mode to text representation
 * @mode: EIRQ mode value
 *
 * Returns: String representation of EIRQ mode
 */
static const char *spi_eirq_mode_str(u8 mode)
{
	/* CSPI_EIRQ_MODE = 0x05 is the standard mode */
	if (mode == CSPI_EIRQ_MODE)
		return "CSPI";
	else if (mode == 0)
		return "OFF";
	else
		return "?";
}

/**
 * spi_target_noti_str - Convert target notification msg[3] to text
 * @msg3: msg[3] value (can be bitmask of multiple notifications)
 * @buf: caller's buffer for the text
 * @size: size of @buf
 *
 * Returns: String representation of all set notification bits
 */
static const char *spi_target_noti_str(u32 msg3, char *buf, size_t size)
{
	int len = 0;

	if (msg3 == 0)
		return "-";

	/* Check each known notification bit/value */
	if ((msg3 & 0xFFFF) == TARGET_NOTI_REQUEST_FW_DOWNLOAD)
		len += scnprintf(buf + len, size - len, "FW_DOWNLOAD ");
	if ((msg3 & 0xFFFF) == TARGET_NOTI_FW_READY_FROM_PS)
		len += scnprintf(buf + len, size - len, "FW_READY_PS ");
	if ((msg3 & 0xFFFF) == TARGET_NOTI_FAILED_TO_ENTER_PS)
		len += scnprintf(buf + len, size - len, "FAIL_ENTER_PS ");
	if ((msg3 & 0xFFFF) == TARGET_NOTI_FW_ENTER_TO_PS)
		len += scnprintf(buf + len, size - len, "FW_ENTER_PS ");
	if ((msg3 & 0xFFFF) == TARGET_NOTI_FW_READY_FROM_WDT)
		len += scnprintf(buf + len, size - len, "FW_READY_WDT ");
	if ((msg3 & 0xFFFF) == TARGET_NOTI_BEACON_UPDATED)
		len += scnprintf(buf + len, size - len, "BEACON_UPD ");

	/* Show upper 16 bits if present */
	if ((msg3 >> 16) != 0)
		len += scnprintf(buf + len, size - len, "[upper:0x%04X] ",
				(msg3 >> 16));

	/* Remove trailing space */
	if (len > 0 && buf[len - 1] == ' ')
		buf[len - 1] = '\0';
	else if (len == 0)
		snprintf(buf, size, "?");

	return buf;
}

/**
 * nrc_spi_reset_slots - Reset SPI RX and TX slot pointers to initial state
 * @hdev: NRC HIF device
 */
void nrc_spi_reset_slots(struct nrc_hif_device *hdev)
{
	if (!hdev)
		return;

	/* Reset SPI pointers as target HW pointers are reset after sleep/reset */
	hdev->slot[RX_SLOT].tail = hdev->slot[RX_SLOT].head = 0;
	/* tail must be 0-based to match the FW's RX head/report, which is a 0-based
	 * count of armed RX buffers. The old -1 ("WIM is first TX") bootstrap value
	 * left a permanent +1 over-credit (host avail = head - tail = armed + 1),
	 * which over-sends one chunk into an unarmed slot once the RX buffer pool
	 * runs low -> dropped chunk -> FW reassembly desync. */
	hdev->slot[TX_SLOT].tail = 0;
	hdev->slot[TX_SLOT].head = TX_SLOT_NUM_MAX;
	/* Seed the FW armed-slot count to the initial credit so the c_spi_avail_slots
	 * gate does not block the first TX before the first status read; it is
	 * overwritten with the FW's real RX-FIFO count on the next
	 * nrc_spi_update_status().
	 */
	hdev->slot[TX_SLOT].count = TX_SLOT_NUM_MAX;

	VBS_PS("SPI slots reset to initial state");
}

/**
 * spi_process_device_status - Process device status and handle special conditions
 * @hdev: NRC HIF device
 * @spi: SPI device
 * @priv: SPI private data
 * @status: Status register data
 * @debug: Debug structure
 * @pending_event: event to deliver after the caller drops SLOT_SYNC_LOCK
 *
 * Returns: 0 to continue with normal processing, 1 to skip slot/credit updates
 *
 * NOTE: This function must NOT call nrc_spi_trigger_event() directly while
 * SLOT_SYNC_LOCK is held by the caller (nrc_spi_update_status). Doing so causes
 * a recursive deadlock: the callback chain (fw_reload → fw_download →
 * spi_hif_wait_rxq_slot) tries to re-acquire the same mutex.
 * Use @pending_event to defer event delivery until after the lock is released.
 */
static int spi_process_device_status(struct nrc_hif_device *hdev,
				     struct spi_device *spi,
				     struct nrc_spi_priv *priv,
				     struct spi_status_reg *status,
				     struct nrc_debug *debug,
				     struct nrc_spi_event_data *pending_event)
{
	u32 target_noti;
	struct nrc_spi_event_data event;

	if ((status->eirq.status & EIRQ_STATUS_DEVICE_READY) &&
	    ((status->msg[3] & 0xffff) == TARGET_NOTI_FAILED_TO_ENTER_PS))
		goto DEVICE_READY;

	/* update */
	if (status->eirq.status & EIRQ_STATUS_DEVICE_SLEEP) {
		if ((status->msg[3] & 0xffff) ==
		    TARGET_NOTI_REQUEST_FW_DOWNLOAD) {
			/*
			 * SPI communication is working, which means device is already awake.
			 * This can happen when:
			 * 1. Firmware crashed/reset during wakeup sequence
			 * 2. FW sends FW_DOWNLOAD instead of FW_READY_FROM_PS
			 *
			 * Solution: Treat as FW_READY_FROM_WDT (firmware recovered)
			 * instead of ignoring, since SPI is clearly functional.
			 */
			if (NRC_PS_IS_WAKING(hdev)) {
				ERR_PS("FW DOWNLOAD during wakeup - treating as firmware recovery (SPI is working)");

				/* Defer: caller triggers after SLOT_SYNC_UNLOCK to avoid
				 * recursive deadlock (fw_reload → spi_hif_wait_rxq_slot
				 * would try to re-acquire slot_sync_lock). */
				pending_event->type =
					NRC_BACKEND_EVT_TARGET_NOTI_FW_READY_FROM_WDT;
			} else {
				/* Normal SLEEP state - FW download request */
				ERR_PS("FW DOWNLOAD request during SLEEP drv=%s ps=%s status:0x%02x msg[3]=0x%08X",
				       NRC_DRV_STATE_STR(hdev),
				       NRC_PS_STATE_STR(hdev),
				       status->eirq.status, status->msg[3]);
			}
			/* Don't update slot and credit in either case */
			return 1;
		}
	}

	/* Handle WDT/FWDW handshake in ROM mode for all supported chips */
	if (status->eirq.status == EIRQ_STATUS_DEVICE_ROM) {
		/*
		 * Device is in ROM mode - need to enable IRQ for target
		 * to proceed with WDT notification sequence.
		 *
		 * WDT sequence on target (nrc_ps_force_eirq_and_wait):
		 * 1. Target raises GPIO30 (EIRQ) to wake host
		 * 2. Target waits for host to set RegHIF_DEVICE_HST_STATS & BIT1
		 * 3. Host must call nrc_cspi_enable_irq to set this bit
		 * 4. Then target calls system_notify_host_msg(WDT_EXPIRED)
		 *
		 * If we don't enable IRQ here, target keeps retrying ("RETRY EIRQ")
		 * and never sends the WDT_EXPIRED notification.
		 *
		 * NOTE: If firmware hard-crashed (WDT fired without graceful handler),
		 * the ROM bootloader does not implement SPI write ACK. These calls
		 * will fail quietly (in_rom_mode_recovery logs them verbose and
		 * keeps them out of spi_err).
		 * rom_mode_write_failed is set in _c_spi_write_reg on any such failure.
		 */
		priv->rom_mode_write_failed = false;
		priv->in_rom_mode_recovery = true;
		nrc_cspi_enable_irq(spi, false,
				    CSPI_EIRQ_A_ENABLE); /* cleanup shadow reg */
		nrc_cspi_enable_irq(spi, true, CSPI_EIRQ_A_ENABLE);
		priv->in_rom_mode_recovery = false;
		/* A_ENABLE includes S_ENABLE bit — sync throttle flag */
		priv->data_irq_disabled = false;

		/* status 0 is routine while awake; only the wake path is of interest */
		if (!NRC_PS_IS_AWAKE(hdev))
			DBG_PS("EIRQ in ROM state: msg3=%08X rxq=%02x write_failed=%d ps=%s",
			       status->msg[3], status->rxq_status[1],
			       priv->rom_mode_write_failed,
			       NRC_PS_STATE_STR(hdev));

		if ((status->msg[3] & 0xFFFF) == TARGET_NOTI_WDT_EXPIRED) {
			WARN_HIF("WDT expired: msg=0x%X status=0x%X",
				 status->msg[3], status->eirq.status);
			return 1; /* skip updates */
		}

		/*
		* This part handles the exception case where the firmware is reset during PS operation.
		* It is equivalent to the download handling logic below.
		*/
		if ((status->msg[3] & 0xFFFF) ==
		    TARGET_NOTI_REQUEST_FW_DOWNLOAD) {
			/* Defer: caller triggers after SLOT_SYNC_UNLOCK to avoid
			 * recursive deadlock (fw_reload → spi_hif_wait_rxq_slot
			 * would try to re-acquire slot_sync_lock). */
			pending_event->type =
				NRC_BACKEND_EVT_TARGET_NOTI_REQUEST_FW_DOWNLOAD;
			/* don't update slot and credit */
			return 1; /* skip updates */
		}

		/*
		 * ROM mode with unrecognized notification — two possible scenarios:
		 *
		 * A. Transient race (firmware actually running, not in ROM):
		 *    During firmware boot, status=0x00 can appear briefly due to a
		 *    race between firmware writing msg[3] and DEVICE_READY. In this
		 *    case nrc_cspi_enable_irq SUCCEEDS (firmware can ACK writes), so
		 *    slot values are sane. Safe to continue with normal slot update.
		 *
		 * B. Hard WDT crash (firmware crashed, ROM bootloader running):
		 *    ROM bootloader cannot ACK SPI writes, so nrc_cspi_enable_irq fails
		 *    (rom_mode_write_failed=true). Device head registers are reset to
		 *    their initial values while host tail pointers reflect past ops.
		 *    Slot update would produce gap >33 and trigger the cascade of
		 *    HIF reset → WIM timeouts → recovery loop × 109.
		 *    Must skip slot update and trigger firmware reload.
		 */
		if (priv->rom_mode_write_failed) {
			WARN_HIF("ROM mode: SPI write ACK failed (write_failed=1, msg=0x%08X, drv=%s) — firmware crashed, triggering reload",
				 status->msg[3], NRC_DRV_STATE_STR(hdev));
			pending_event->type = NRC_BACKEND_EVT_TARGET_NOTI_REQUEST_FW_DOWNLOAD;
			return 1; /* skip slot update — prevent cascade */
		}

		/*
		 * nrc_cspi_enable_irq succeeded (or was skipped via shadow dedup):
		 * firmware is likely alive, this is a transient race condition.
		 * Allow slot update to proceed normally.
		 */
		VBS_HIF("ROM mode transient (write_failed=0, msg=0x%08X, drv=%s) — slot update allowed",
			status->msg[3], NRC_DRV_STATE_STR(hdev));
		return 0; /* continue with normal slot/credit update */
	}

DEVICE_READY:
	/* Device Ready after FW download, WDT Reset, or Deep sleep */
	if (status->eirq.status & EIRQ_STATUS_DEVICE_READY) {
		target_noti = status->msg[3] & 0xffff;

		/*
		 * A wake (0xDC: FW download request - deep sleep wake, also boot
		 * and FW reload; 0xEC: FW ready) keeps the system out of suspend
		 * until it is served. Each step of a wake comes within
		 * NRC_PS_WAKE_STEP_MS (the core's wake watchdog) and renews the
		 * hold; the hold ends on its own, so no path has to release it.
		 * Without a wakeup source on the device (only ANDROID builds
		 * register one) it does nothing.
		 */
		if (target_noti == TARGET_NOTI_REQUEST_FW_DOWNLOAD ||
		    target_noti == TARGET_NOTI_FW_READY_FROM_PS)
			pm_wakeup_event(&spi->dev, NRC_PS_WAKE_STEP_MS);

		/*
		 * Unpark RX thread when device is fully ready, BUT:
		 * - Skip for REQUEST_FW_DOWNLOAD (0xDC): Target is in WAKING state,
		 *   FW download in progress, not ready for normal SPI communication
		 * - For FW_READY_FROM_PS (0xEC): Device fully awake, ready for operation
		 * - For FW_READY_FROM_WDT: Device reset complete, ready for operation
		 */
		if (target_noti != TARGET_NOTI_REQUEST_FW_DOWNLOAD) {
			if (priv->kthread &&
			    atomic_read(&priv->rx_thread_parked)) {
				kthread_unpark(priv->kthread);
				atomic_set(&priv->rx_thread_parked, 0);
				VBS_PS("RX thread unparked on DEVICE_READY (noti=0x%04X)",
				       target_noti);
			}
		} else {
			VBS_PS("DEVICE_READY with REQUEST_FW_DOWNLOAD (0xDC)");
		}

		if (nrc_spi_target_noti_to_event(target_noti, &event.type)) {
			/* Defer: caller triggers after SLOT_SYNC_UNLOCK to avoid
			 * recursive deadlock (some callbacks call fw_reload →
			 * spi_hif_wait_rxq_slot → re-acquire slot_sync_lock). */
			*pending_event = event;
		} else if (target_noti != 0) {
			/* Unknown non-zero target notification - log error */
			ERR_HIF("Unknown TARGET_NOTI: 0x%04X", target_noti);
		}

		/* Handle specific target notifications in SPI before forwarding to HAL */
		switch (status->msg[3] & 0xffff) {
		case TARGET_NOTI_BEACON_UPDATED:
			debug->g_nrc_beacon_updated++;
			//DBG_STATE("TARGET_NOTI_BEACON_UPDATED");
			break;
		case TARGET_NOTI_WDT_EXPIRED:
			/*
			 * WDT expired - target is rebooting.
			 * HAL callback will handle:
			 * 1. If drv_state == PS: set fw_state to ACTIVE
			 * 2. Set drv_state = REBOOT
			 * 3. Reset slot/credit (spi_config_fw equivalent)
			 * 4. WIM cleanup
			 * 5. Forward to frontend for connection_loss if needed
			 */
			ERR_HIF("FW CRASH: WDT expired, target rebooting");
			break;
		case TARGET_NOTI_FW_READY_FROM_PS:
			nrc_spi_reset_slots(hdev);
			nrc_spi_hif_rx_thread_resume(hdev);
			/* IRQ handler already logged FW_READY_FROM_PS */
			return 0; /* continue with normal update */
		case TARGET_NOTI_FAILED_TO_ENTER_PS:
			DBG_PS("Wake-up by FAILED_TO_ENTER_PS");
			return 0; /* continue with normal update */
		case TARGET_NOTI_FW_READY_FROM_WDT:
			/*
			 * FW ready after WDT - HAL callback will handle:
			 * 1. PS state to WAKE
			 * 2. Reset slot/credit
			 * 3. Set drv_state = RUNNING
			 * 4. Forward to frontend for ieee80211_restart_hw
			 */
			nrc_spi_reset_slots(hdev);
			nrc_spi_hif_rx_thread_resume(hdev);
			DBG_STATE(
				"FW ready from WDT - RX thread resumed and pointers reset");
			return 0; /* continue with normal update */
		case TARGET_NOTI_FW_ENTER_TO_PS:
			/*
			 * FW enters to sleep silently
			 */
			/* notify target int is received */
			/* cleanup shadow reg */
			nrc_cspi_enable_irq(spi, true, CSPI_EIRQ_A_ENABLE);
			nrc_cspi_enable_irq(spi, false, CSPI_EIRQ_A_ENABLE);
			/* A_ENABLE includes S_ENABLE bit — sync throttle flag */
			priv->data_irq_disabled = true;
			/* FW entered PS - keep fw.state as ACTIVE (FW still running) */
			DBG_PS("Wake-up by FW_ENTER_TO_PS");
			break;
		}
		/* don't update slot and credit */
		return 1; /* skip updates */
	}

	return 0; /* continue with normal update */
}

/**
 * spi_update_credits - Update credit rear pointers and report to HAL
 * @spi: SPI device
 * @hdev: NRC HIF device
 * @status: Current status register data
 *
 * This function updates the credit rear pointers from the status register
 * messages and then allocates/sends a WIM_EVENT_CREDIT_REPORT back to the HAL
 * to notify it of available TX credits.
 */
static void spi_update_credits(struct spi_device *spi,
			       struct nrc_hif_device *hdev,
			       struct spi_status_reg *status)
{
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);
	struct sk_buff *skb;
	struct hif *hif;
	struct wim *wim;
	struct wim_credit_report *cr;
	unsigned long flags;
	u32 rear;
	int ac, i;
	int size = sizeof(*hif) + sizeof(*wim) + sizeof(*cr);

	/* 1. Update internal credit rear pointers */
	rear = __be32_to_cpu(status->msg[1]);

	CREDIT_LOCK(hdev, flags);

	for (ac = 0; ac < 4 && ac < ARRAY_SIZE(hdev->credit.rear); ac++) {
		hdev->credit.rear[ac] = (rear >> (8 * ac)) & 0xff;
	}

	rear = __be32_to_cpu(status->msg[2]);

	if (hdev->hw_queues == 6) {
		for (ac = 0; ac < 4 && (4 + ac) < ARRAY_SIZE(hdev->credit.rear);
		     ac++) {
			hdev->credit.rear[4 + ac] = (rear >> (8 * ac)) & 0xff;
		}
	} else if (hdev->hw_queues == 11) {
		for (ac = 0; ac < 4 && (6 + ac) < ARRAY_SIZE(hdev->credit.rear);
		     ac++) {
			hdev->credit.rear[6 + ac] = (rear >> (8 * ac)) & 0xff;
		}
	} else {
		VBS_BUS("transient queue config: %d", hdev->hw_queues);
	}

	CREDIT_UNLOCK(hdev, flags);

	/* 2. Prepare and send credit report SKB back to HAL */
	if (!spi_check_core_refs(priv, __func__)) {
		ERR("Invalid core module references");
		return;
	}

	if (!once) {
		DBG_CREDIT("Credit skb not sent yet");
		once = true;
		return;
	}

	skb = dev_alloc_skb(size);
	if (!skb) {
		ERR("Failed to allocate credit skb");
		return;
	}
	NRC_SKB_TRACK_ALLOC(hdev, skb, HIF_TYPE_WIM, true, false);

	hif = (void *)skb->data;
	hif->type = HIF_TYPE_WIM;
	hif->subtype = HIF_WIM_SUB_EVENT;
	hif->vifindex = 0;
	hif->len = sizeof(*wim) + sizeof(*cr);

	wim = (void *)((u8 *)hif + sizeof(*hif));
	wim->event = WIM_EVENT_CREDIT_REPORT;

	cr = (void *)((u8 *)wim + sizeof(*wim));
	cr->h.type = WIM_TLV_AC_CREDIT_REPORT;
	cr->h.len = sizeof(struct wim_credit_report_param);
	cr->v.change_index = 0;

	CREDIT_LOCK(hdev, flags);
	for (i = 0; i < CREDIT_QUEUE_MAX && i < ARRAY_SIZE(cr->v.ac); i++) {
		u8 room = 0;

		if (i >= ARRAY_SIZE(hdev->credit.front) ||
		    i >= ARRAY_SIZE(hdev->credit.rear) ||
		    i >= ARRAY_SIZE(hdev->credit.credit_max)) {
			ERR("Credit index %d out of bounds", i);
			break;
		}

		room = (u8)(hdev->credit.front[i] - hdev->credit.rear[i]);

		room = min(hdev->credit.credit_max[i], room);
		cr->v.ac[i] = hdev->credit.credit_max[i] - room;

		DBG_CREDIT("credit[%d]=%d f=%d r=%d", i, cr->v.ac[i],
			   hdev->credit.front[i], hdev->credit.rear[i]);
	}
	CREDIT_UNLOCK(hdev, flags);

	skb_put(skb, hif->len + sizeof(*hif));

	/* Forward credit packet to HAL using unified function */
	spi_forward_rx_packet(hdev, skb, __func__);
}

/**
 * nrc_spi_enable_data_interrupt - Enable SPI data-ready interrupts
 * @spi: SPI device
 * @priv: SPI private data
 * @reason: Reason for enabling (for logging)
 *
 * Always re-asserts the S IRQ enable bit in HW (actual SPI write is
 * deduplicated by the shadow register inside nrc_cspi_enable_irq).
 * Log is emitted only on state transitions (disabled→enabled) to
 * avoid spam. Repeated calls act as a safety net in case HW state
 * drifts out of sync with the flag.
 */
void nrc_spi_enable_data_interrupt(struct spi_device *spi,
				   struct nrc_spi_priv *priv, const char *reason)
{
	if (!spi || !priv)
		return;

	/* Always re-assert HW bit; shadow register deduplicates the SPI write */
	nrc_cspi_enable_irq(spi, true, CSPI_EIRQ_S_ENABLE);

	if (priv->data_irq_disabled) {
		VBS_IRQ("IRQ: Enable data interrupt (reason: %s)", reason);
		priv->data_irq_disabled = false;
	}
}

/**
 * spi_disable_data_interrupt - Disable SPI data-ready interrupts
 * @spi: SPI device
 * @priv: SPI private data
 * @reason: Reason for disabling (for logging)
 *
 * Always writes to HW. Log emitted only on state transitions.
 */
static void spi_disable_data_interrupt(struct spi_device *spi,
				       struct nrc_spi_priv *priv, const char *reason)
{
	if (!spi || !priv)
		return;

	/* Always write HW bit; shadow register deduplicates the SPI write */
	nrc_cspi_enable_irq(spi, false, CSPI_EIRQ_S_ENABLE);

	if (!priv->data_irq_disabled) {
		VBS_IRQ("IRQ: Disable data interrupt (reason: %s)", reason);
		priv->data_irq_disabled = true;
	}
}

/**
 * spi_optimize_irq_frequency - Throttles IRQ frequency on low-spec CPUs
 * @spi: SPI device
 * @priv: SPI private data
 * @hdev: NRC HIF device
 *
 * If RX/TX slots are sufficiently full, temporarily disable the secondary
 * interrupt (CSPI_EIRQ_S_ENABLE) to give the rx_thread priority to process
 * existing data before the next hardware interrupt fires.
 * When slots drain below threshold, re-enable the interrupt so the rx_thread
 * can be woken again — without this, IRQ stays off and rx_thread stalls.
 *
 * Guards against redundant calls using data_irq_disabled flag to prevent log
 * spam. The flag is always kept in sync by spi_enable/disable_data_interrupt,
 * even when those functions are called directly from other code paths (e.g.
 * the rx_thread loop at line 638), so the guard here is always accurate.
 */
static void spi_optimize_irq_frequency(struct spi_device *spi,
				       struct nrc_spi_priv *priv,
				       struct nrc_hif_device *hdev)
{
#define EXTRA_SLOT 1
	bool throttle = (c_spi_num_slots(hdev, RX_SLOT) >=
				 (hdev->max_slot_num + EXTRA_SLOT) &&
			 c_spi_num_slots(hdev, TX_SLOT) >= hdev->max_slot_num);
#undef EXTRA_SLOT

	if (throttle && !priv->data_irq_disabled)
		spi_disable_data_interrupt(spi, priv,
					   "slots full (throttling)");
	else if (!throttle && priv->data_irq_disabled)
		nrc_spi_enable_data_interrupt(spi, priv,
					      "slots drained (re-enable)");
}

/**
 * spi_debug_flow_control - Trace slot and credit state (VBS, SLOT/CREDIT categories)
 * @hdev: NRC HIF device
 */
static void spi_debug_flow_control(struct nrc_hif_device *hdev)
{
	int ac;

	VBS_SLOT("RX slot: t_snt=%d h_rcv=%d diff=%d", hdev->slot[RX_SLOT].head,
		 hdev->slot[RX_SLOT].tail,
		 hdev->slot[RX_SLOT].head - hdev->slot[RX_SLOT].tail);

	VBS_SLOT("TX slot: t_rdy=%d h_snt=%d diff=%d", hdev->slot[TX_SLOT].head,
		 hdev->slot[TX_SLOT].tail,
		 hdev->slot[TX_SLOT].head - hdev->slot[TX_SLOT].tail);

	for (ac = 0; ac < hdev->hw_queues; ac++) {
		VBS_CREDIT("AC%d: h_snt=%d t_rcv=%d credit=%d pend=%d", ac,
			   hdev->credit.front[ac], hdev->credit.rear[ac],
			   atomic_read(&hdev->credit.tx_credit[ac]),
			   atomic_read(&hdev->credit.tx_pend[ac]));
	}
}

int nrc_spi_update_status(struct nrc_hif_device *hdev)
{
	struct spi_device *spi = nrc_spi_get_device();
	struct nrc_spi_priv *priv = spi_get_drvdata(spi);
	struct spi_status_reg *status = &priv->hw.status;
	struct nrc_debug *debug;
	struct nrc_spi_event_data pending_event;
	char st_buf[32], noti_buf[128];	/* log text only */
	bool need_tx_reset = false;
	bool need_rx_reset = false;
	int ret;
	if (!spi_check_core_refs(priv, __func__) || !hdev) {
		return -EINVAL;
	}

	debug = hdev->debug;

	/* Note: Continue update_status even when RX thread is parked (SLEEP/WAKING)
	 * - Need to read status register to clear IRQ (prevent IRQ storm)
	 * - Need to detect FW_READY and other device notifications
	 * - RX packet processing will be skipped anyway (RX thread is parked)
	 */

	SLOT_SYNC_LOCK();
	ret = nrc_cspi_read_regs(spi, C_SPI_EIRQ_MODE, (void *)status,
				 sizeof(*status));
	if (ret < 0) {
		SLOT_SYNC_UNLOCK();
		return ret;
	}

	VBS_BUS("EIRQ st:%02x(%s) md:%s en:%02x msg3:%08X(%s)",
		status->eirq.status,
		spi_eirq_status_str(status->eirq.status, st_buf, sizeof(st_buf)),
		spi_eirq_mode_str(status->eirq.mode), status->eirq.enable,
		status->msg[3],
		spi_target_noti_str(status->msg[3], noti_buf, sizeof(noti_buf)));

	/* Process device status and check if we should skip slot/credit updates.
	 * IMPORTANT: spi_process_device_status must NOT call nrc_spi_trigger_event
	 * while we hold SLOT_SYNC_LOCK. pending_event is set instead, and triggered
	 * below after the lock is released to prevent recursive mutex deadlock. */
	memset(&pending_event, 0, sizeof(pending_event));
	ret = spi_process_device_status(hdev, spi, priv, status, debug,
					&pending_event);
	if (pending_event.type != 0)
		DBG_PS("noti %s: st=%02x(%s) en=%02x rxq=%02x msg3=%08X ps=%s drv=%s",
		       spi_target_noti_str(status->msg[3], noti_buf,
					   sizeof(noti_buf)),
		       status->eirq.status,
		       spi_eirq_status_str(status->eirq.status, st_buf,
					   sizeof(st_buf)),
		       status->eirq.enable, status->rxq_status[1],
		       status->msg[3], NRC_PS_STATE_STR(hdev),
		       NRC_DRV_STATE_STR(hdev));
	if (ret) {
		SLOT_SYNC_UNLOCK();
		if (pending_event.type != 0)
			nrc_spi_trigger_event(&pending_event);
		goto done;
	}

	/*
	 * Skip slot/credit update during SLEEPING or SLEEP state.
	 * While the FW is shutting down the SPI bus for deep sleep, a racing
	 * IRQ can call nrc_spi_update_status() and read garbage head/tail values,
	 * triggering false desync warnings. Slot counts are irrelevant while TX
	 * is blocked; they will be refreshed on the first update after wake.
	 *
	 * Also force RX tail = head so c_spi_num_slots() returns 0 and the
	 * nrc_spi_rx_thread does not attempt a read against the sleeping device.
	 */
	if (NRC_PS_IS_SLEEPING(hdev) || NRC_DRV_IS_ASLEEP(hdev)) {
		hdev->slot[RX_SLOT].tail = hdev->slot[RX_SLOT].head;
		SLOT_SYNC_UNLOCK();
		if (pending_event.type != 0)
			nrc_spi_trigger_event(&pending_event);
		goto done;
	}

	/* update slot according to register set by target */
	hdev->slot[TX_SLOT].count = status->rxq_status[1] & RXQ_SLOT_COUNT;
	hdev->slot[RX_SLOT].count = status->txq_status[1] & TXQ_SLOT_COUNT;

	/* Update slot heads and log only when changed */
	{
		int new_rx_head = __be32_to_cpu(status->msg[0]) & 0xffff;
		int new_tx_head = __be32_to_cpu(status->msg[0]) >> 16;

		if (hdev->slot[RX_SLOT].head != new_rx_head) {
			int old_readable = hdev->slot[RX_SLOT].head -
					   hdev->slot[RX_SLOT].tail;
			int old_head = hdev->slot[RX_SLOT].head;
			hdev->slot[RX_SLOT].head = new_rx_head;
			DBG_SLOT(
				"Update RX HEAD: %d -> %d (TAIL=%d, readable=%d->%d/%d)",
				old_head, new_rx_head, hdev->slot[RX_SLOT].tail,
				old_readable, c_spi_num_slots(hdev, RX_SLOT),
				hdev->slot[RX_SLOT].count);
		}

		if (hdev->slot[TX_SLOT].head != new_tx_head) {
			int old_avail = hdev->slot[TX_SLOT].head -
					hdev->slot[TX_SLOT].tail;
			int old_head = hdev->slot[TX_SLOT].head;
			hdev->slot[TX_SLOT].head = new_tx_head;
			DBG_SLOT(
				"Update TX HEAD: %d -> %d (TAIL=%d, avail=%d->%d/%d)",
				old_head, new_tx_head, hdev->slot[TX_SLOT].tail,
				old_avail, c_spi_num_slots(hdev, TX_SLOT),
				hdev->slot[TX_SLOT].count);
		}
	}

	/* Initial TX state is head=TX_SLOT_NUM_MAX, tail=0, which is a gap of
	 * TX_SLOT_NUM_MAX. Any value above it means pointers have
	 * desynchronized (e.g. wrapped around).
	 *
	 * NOTE: nrc_spi_hif_reset_rx must NOT be called while SLOT_SYNC_LOCK
	 * is held — they call disable_irq → synchronize_irq, which waits for
	 * the IRQ handler thread. That thread also acquires SLOT_SYNC_LOCK,
	 * causing a deadlock. Instead, set flags here and call after unlock.
	 */
	if (c_spi_num_slots(hdev, TX_SLOT) > TX_SLOT_NUM_MAX) {
		WRN("TX_gap:%u head:%u vs tail:%u (ps=%s)",
		    c_spi_num_slots(hdev, TX_SLOT), hdev->slot[TX_SLOT].head,
		    hdev->slot[TX_SLOT].tail, NRC_PS_STATE_STR(hdev));
		hdev->slot[TX_SLOT].tail = hdev->slot[TX_SLOT].head;
		if (NRC_PS_IS_AWAKE(hdev))
			need_tx_reset = true;
	}

	if (c_spi_num_slots(hdev, RX_SLOT) > 32) {
		WRN("RX_gap:%u head:%u vs tail:%u (ps=%s)",
		    c_spi_num_slots(hdev, RX_SLOT), hdev->slot[RX_SLOT].head,
		    hdev->slot[RX_SLOT].tail, NRC_PS_STATE_STR(hdev));
		hdev->slot[RX_SLOT].tail = hdev->slot[RX_SLOT].head;
		if (NRC_PS_IS_AWAKE(hdev))
			need_rx_reset = true;
	}

	SLOT_SYNC_UNLOCK();

	/*
	 * Deferred slot reset — safe now that SLOT_SYNC_LOCK is released.
	 *
	 * Use nrc_spi_reset_slot_tx/rx() (IRQ-thread-safe) instead of
	 * nrc_spi_hif_reset_rx() (process context only).
	 *
	 * nrc_spi_hif_reset_rx() calls disable_irq() → synchronize_irq(),
	 * which waits for this IRQ thread to finish — causing a self-deadlock.
	 * nrc_spi_reset_slot_tx/rx() only corrects local slot counters; no IRQ
	 * control, no WIM command. FW-side sync is not needed here: the local
	 * correction above (tail = head) already prevents further bad reads,
	 * and FW re-establishes clean state via the normal FW_READY flow.
	 */
	if (need_tx_reset)
		nrc_spi_reset_slot_tx(hdev);
	if (need_rx_reset)
		nrc_spi_reset_slot_rx(hdev);

	/* Trigger any event deferred by spi_process_device_status (return 0 path).
	 * This covers DEVICE_READY events like FW_READY_FROM_PS / FW_READY_FROM_WDT
	 * that set pending_event but returned 0 to continue normal slot/credit update. */
	if (pending_event.type != 0)
		nrc_spi_trigger_event(&pending_event);

	/* Update credit rear pointers and report to HAL */
	spi_update_credits(spi, hdev, status);

	/* Slot and credit trace (VBS, SLOT/CREDIT) */
	spi_debug_flow_control(hdev);

	/* Throttles IRQ frequency on low-spec CPUs if slots are full */
	spi_optimize_irq_frequency(spi, priv, hdev);

	/* Wake up appropriate threads based on slot availability */
	if (c_spi_num_slots(hdev, RX_SLOT) > 0)
		wake_up_interruptible(&priv->rx_wait);
	if (c_spi_num_slots(hdev, TX_SLOT) > 0)
		wake_up_interruptible(&priv->tx_wait);

done:
	return 0;
}
/**
 * spi_irq_handler - Common IRQ handler for both threaded and workqueue modes
 * @hdev: HIF device structure (must not be NULL)
 *
 * Processes SPI interrupts by updating device status.
 * nrc_spi_update_status() will wake appropriate threads based on slot availability.
 * Called condition: hdev must be non-NULL and core references must be ready.
 */
static void spi_irq_handler(struct nrc_hif_device *hdev)
{
	struct nrc_spi_priv *priv = nrc_spi_get_priv();

	if (!hdev || !priv) {
		return;
	}

	VBS_BUS("%s", __func__);

	/* Update device status and wake appropriate threads */
	nrc_spi_update_status(hdev);
}

/* Threaded IRQ handler - runs in thread context */
irqreturn_t nrc_spi_irq(int irq, void *data)
{
	struct nrc_hif_device *hdev = data;

	if (hdev) {
		spi_irq_handler(hdev);
	}

	return IRQ_HANDLED;
}

static void spi_poll_status(struct work_struct *work)
{
	struct nrc_spi_priv *priv = nrc_spi_get_priv();

	if (!priv || !priv->hdev)
		return;

	/* If RX thread is parked (SLEEP/WAKING), skip work processing */
	if (atomic_read(&priv->rx_thread_parked))
		return;

	/* Update device status and wake appropriate threads */
	nrc_spi_update_status(priv->hdev);
}

int nrc_spi_poll_thread(void *data)
{
	struct nrc_hif_device *hdev = (struct nrc_hif_device *)data;
	struct nrc_spi_priv *priv = (struct nrc_spi_priv *)hdev->priv;
	int gpio = nrc_spi_gpio_irq;
	int interval = priv->polling_interval;
	int ret;

	DBG_HIF("poll_thread: gpio=%d interval=%d", gpio, interval);

	/* polling_interval is a module parameter */
	if (interval <= 0) {
		ERR("invalid polling_interval %d", interval);
		return -EINVAL;
	}

	interval *= 1000;

	while (!kthread_should_stop()) {
		if (gpio < 0) {
			/* nrc_spi_irq() -> nrc_spi_update_status() wakes the threads */
			nrc_spi_irq(-1, hdev);
		} else {
			ret = gpio_get_value_cansleep(gpio);

			if (ret < 0)
				ERR("%s: gpio_get_value_cansleep() failed, ret=%d",
				    __func__, ret);
			else if (ret == !!(CSPI_EIRQ_MODE & 1))
				nrc_spi_irq(gpio, hdev);
		}

		usleep_range(interval, interval + 100);
	}

	return 0;
}

/* spi_ops structure moved to nrc-spi-ops.c for cleaner separation */

#define MAX_ENABLE_IRQ_RETRY 3
#define MAX_ENABLE_IRQ_DELAY 5

static DEFINE_MUTEX(irq_mutex);

void nrc_cspi_enable_irq(struct spi_device *spi, bool enable, u8 mask)
{
	int ret = 0, retry = 0;
	u8 m = 0, e = 0x00;
	static u8 shadow = 0;
	u8 tmp;

	mutex_lock(&irq_mutex);

	if (mask == CSPI_EIRQ_A_ENABLE) {
		m = enable ? CSPI_EIRQ_MODE : 0;
		for (retry = 0; retry < MAX_ENABLE_IRQ_RETRY; retry++) {
			ret = c_spi_write_reg(spi, C_SPI_EIRQ_MODE, m);
			if (ret) {
				DBG_HIF("enable_irq: mode write retry %d",
					retry + 1);
				mdelay(MAX_ENABLE_IRQ_DELAY);
				continue;
			}
			break;
		}
	}

	tmp = enable ? (shadow | mask) : (shadow & ~mask);
	if (tmp == shadow) {
		goto skip;
	}

	for (retry = 0; retry < MAX_ENABLE_IRQ_RETRY; retry++) {
		ret = nrc_cspi_read_regs(spi, C_SPI_EIRQ_ENABLE, &e, sizeof(u8));
		if (ret) {
			DBG_HIF("enable_irq: read retry %d", retry + 1);
			mdelay(MAX_ENABLE_IRQ_DELAY);
			continue;
		}
		break;
	}

	e = enable ? (e | mask) : (e & ~mask);

	/* uCode Wake-up --> uCode Interrupt --> Host IRQ Handler --> HIF Enabled case */

	for (retry = 0; retry < MAX_ENABLE_IRQ_RETRY; retry++) {
		ret = c_spi_write_reg(spi, C_SPI_EIRQ_ENABLE, e);
		if (ret) {
			DBG_HIF("enable_irq: enable write retry %d", retry + 1);
			mdelay(MAX_ENABLE_IRQ_DELAY);
			continue;
		}
		break;
	}

	shadow = e;
skip:
	mutex_unlock(&irq_mutex);
}

void nrc_cspi_config(struct nrc_spi_priv *priv, struct nrc_hif_device *hdev)
{
	struct spi_sys_reg *sys = &priv->hw.sys;
	static u16 last_chip_id = 0;
	static u32 last_sw_id = 0;
	static u32 last_board_id = 0;
	bool config_changed = false;

	/* Initialize slot sizes in hdev instead of priv */
	hdev->slot[TX_SLOT].size = TX_SLOT_SIZE;
	hdev->slot[RX_SLOT].size = RX_SLOT_SIZE;

	switch (sys->chip_id) {
	case 0x7391:
	case 0x7292:
	case 0x7392:
	case 0x4791:
	case 0x5291:
	case 0x7394:
		/* These chips require software slot synchronization */
		priv->slot_sync_auto = false;
		break;
	case 0x6201:
		/* This chip supports hardware slot synchronization */
		priv->slot_sync_auto = true;
		break;
	default:
		/*
		 * Unknown chipset: keep the current slot sync setting instead of
		 * taking the kernel down. Probe rejects unsupported chip ids.
		 */
		ERR("Unknown chipset %04x", sys->chip_id);
		break;
	}

	/* maybe 4, 32 is for batman-adv, see hw->max_mtu in nrc-mac80211.c */
	hdev->max_slot_num =
		DIV_ROUND_UP(sizeof(struct hif) + ETH_DATA_LEN + 32,
			     hdev->slot[RX_SLOT].size);

	/* Check if configuration changed */
	if (last_chip_id != sys->chip_id || last_sw_id != sys->sw_id ||
	    last_board_id != sys->board_id) {
		config_changed = true;
		last_chip_id = sys->chip_id;
		last_sw_id = sys->sw_id;
		last_board_id = sys->board_id;
	}

	/* Print chip info only on first config or when values change */
	if (config_changed) {
		INFO("Newracom IEEE802.11 C-SPI: chipid=%04x, sw_id=%04x, board_id=%04X",
		     sys->chip_id, sys->sw_id, sys->board_id);
		if (sys->sw_id == SW_MAGIC_FOR_BOOT)
			INFO("Boot loader");
		else if (sys->sw_id == SW_MAGIC_FOR_FW)
			INFO("Firmware");
	}

	nrc_cspi_enable_irq(priv->spi, false,
			    CSPI_EIRQ_A_ENABLE); /* cleanup shadow reg */
	nrc_cspi_enable_irq(priv->spi, nrc_spi_gpio_irq >= 0 ? true : false,
			    CSPI_EIRQ_A_ENABLE);
	/* A_ENABLE includes S_ENABLE bit — sync throttle flag */
	priv->data_irq_disabled = false;
}

/*
 * Chip reset. Two mechanisms exist and only one is usable on a given board:
 *
 *   nrc_cspi_hw_reset() pulses the dedicated reset line. It is the only reset
 *   that works when the chip has stopped answering on the bus, which is the
 *   case while it is still coming out of a cold power-up.
 *
 *   nrc_cspi_sw_reset() writes the reset magic over C-SPI. It requires the chip
 *   to be listening, so it cannot recover an unresponsive target.
 *
 * nrc_cspi_reset() is the single entry point used by the HIF ops: prefer the
 * hardware line when the board provides one, otherwise fall back to the bus
 * write.
 */
static int nrc_cspi_hw_reset(struct nrc_spi_priv *priv)
{
	if (!priv)
		return -EINVAL;

	/*
	 * The reset line has to be named explicitly, either by the device tree
	 * or by the spi_reset_gpio module parameter, and the device tree wins
	 * when both are present. A board that names neither has no line to
	 * pulse, so report no device and let the caller use the soft reset.
	 *
	 * The parameter is a global GPIO number, which is only correct while
	 * the SoC gpiochip base is 0. Raspberry Pi kernels from 6.x place that
	 * chip at base 512, so the same physical pin is 516 there; boards on
	 * such kernels use the device tree instead.
	 */
#if defined(NRC_SPI_USE_DT)
	if (priv->reset_gpio) {
		/* Assert (active low line, so a 1 here drives reset) */
		gpiod_set_value_cansleep(priv->reset_gpio, 1);
		msleep(10);
		gpiod_set_value_cansleep(priv->reset_gpio, 0);
		INFO("Chip reset: hardware line (dt gpio)");
		return 0;
	}
#endif
	if (priv->reset_gpio_num < 0)
		return -ENODEV;

	nrc_gpio_set_value(priv->reset_gpio_num, 0);
	msleep(10);
	nrc_gpio_set_value(priv->reset_gpio_num, 1);
	INFO("Chip reset: hardware line (param gpio %d)", priv->reset_gpio_num);
	return 0;
}

static void nrc_cspi_sw_reset(struct spi_device *spi)
{
	/* 0xC8 is the magic value that asks the device to reset itself. */
	c_spi_write_reg(spi, C_SPI_DEVICE_STATUS, 0xC8);
	INFO("Chip reset: soft reset over C-SPI");
}

/*
 * A reset line that does not reach the chip (an RPi5 and an RK3576 bench: the
 * device tree names one, the board does not wire it) leaves the firmware
 * running. A chip that was reset does not answer as firmware right after the
 * pulse; one that does is reset over the bus.
 */
static bool nrc_cspi_fw_still_running(struct nrc_spi_priv *priv,
				      struct spi_device *spi)
{
	struct spi_sys_reg sys;
	bool poll = priv->boot_poll;
	int ret;

	priv->boot_poll = true;	/* a read that fails here is the reset at work */
	ret = nrc_spi_read_sys_reg(spi, &sys);
	priv->boot_poll = poll;

	return ret == 0 && (sys.status & 0x1) &&
	       (sys.sw_id & 0xFFFF) == NRC_SW_ID &&
	       ((sys.sw_id >> 16) & 0xFFFF) == sys.chip_id;
}

void nrc_cspi_reset(struct nrc_spi_priv *priv, struct spi_device *spi)
{
	if (nrc_cspi_hw_reset(priv) == 0 &&
	    !nrc_cspi_fw_still_running(priv, spi))
		return;

	nrc_cspi_sw_reset(spi);
}

/*
 * Request the HW reset GPIO given by the spi_reset_gpio module param.
 * Used only when DT reset-gpios is absent; DT always takes precedence.
 */
static int nrc_cspi_reset_gpio_param_request(struct nrc_spi_priv *priv)
{
	struct gpio_desc *desc;

	if (!priv || nrc_spi_reset_gpio < 0)
		return 0; /* soft-reset: no param GPIO */
#if defined(NRC_SPI_USE_DT)
	if (priv->reset_gpio)
		return 0; /* DT reset-gpios present, param ignored */
#endif
	desc = nrc_gpio_request(nrc_spi_reset_gpio, "nrc-reset");
	if (IS_ERR(desc))
		return PTR_ERR(desc);
	/* Deasserted (active low): drive high. */
	nrc_gpio_direction_output(nrc_spi_reset_gpio, 1);
	priv->reset_gpio_num = nrc_spi_reset_gpio;
	INFO("HW reset via module param GPIO %d", nrc_spi_reset_gpio);
	return 0;
}

static void nrc_cspi_reset_gpio_param_free(struct nrc_spi_priv *priv)
{
	if (!priv || priv->reset_gpio_num < 0)
		return;
	nrc_gpio_free(priv->reset_gpio_num);
	priv->reset_gpio_num = -1;
}

/*
 * Claim the reset and IRQ GPIOs. Returns 0 or the cause of the failure (e.g.
 * -EBUSY, or -EPROBE_DEFER while the GPIO controller is not ready yet).
 */
int nrc_cspi_gpio_alloc(struct spi_device *spi)
{
	struct gpio_desc *desc;
	int ret;

#if defined(NRC_SPI_USE_DT)
	desc = devm_gpiod_get_optional(&spi->dev, "reset", GPIOD_OUT_LOW);
	if (IS_ERR(desc)) {
		ret = PTR_ERR(desc);
		goto err;
	}
	((struct nrc_spi_priv *)(spi->dev.platform_data))->reset_gpio = desc;
#endif

	/*
	 * Claim the reset GPIO named by the spi_reset_gpio module param.
	 * With DT this is only the fallback for a missing reset-gpios; without
	 * DT it is the only way to pick the reset GPIO at runtime, so the
	 * request must not be tied to NRC_SPI_USE_DT.
	 */
	ret = nrc_cspi_reset_gpio_param_request(spi->dev.platform_data);
	if (ret < 0)
		goto err;

	/* Power save GPIO allocation moved to HAL initialization -
	 * will be handled when power_save parameter is available via nw structure */

#ifndef NRC_SPI_USE_DT /* spi->irq is real irq number, not gpio number by setting in dts */
	if (nrc_spi_gpio_irq >= 0) {
		/* Claim gpio used for irq */
		desc = nrc_gpio_request(nrc_spi_gpio_irq, "nrc-spi-irq");
		if (IS_ERR(desc)) {
			ret = PTR_ERR(desc);
			goto err_rst_free;
		}
		nrc_gpio_direction_input(nrc_spi_gpio_irq);
	}
#endif

	return 0;

#ifndef NRC_SPI_USE_DT
err_rst_free:
#endif
err:
	/* Safe when the param GPIO was never claimed (reset_gpio_num == -1) */
	nrc_cspi_reset_gpio_param_free(spi->dev.platform_data);
	return ret;
}

void nrc_cspi_gpio_free(struct spi_device *spi)
{
	/* Release param HW reset GPIO if it was requested. */
	nrc_cspi_reset_gpio_param_free(spi->dev.platform_data);

	/* Power save GPIO cleanup moved to HAL cleanup */

#ifndef NRC_SPI_USE_DT /* spi->irq is real irq number, not gpio number by setting in dts */
	if (nrc_spi_gpio_irq >= 0)
		nrc_gpio_free(nrc_spi_gpio_irq);
#endif
}

struct nrc_spi_priv *nrc_cspi_alloc(struct spi_device *dev)
{
	struct nrc_spi_priv *priv;

	priv = kzalloc(sizeof(*priv), GFP_KERNEL);
	if (!priv) {
		return NULL;
	}

	dev->dev.platform_data =
		priv; /* spi_device can refer to nrc_spi_priv */
	/* some api still uses dev_get_platdata */
	priv->spi = dev;

	init_waitqueue_head(&priv->tx_wait);
	init_waitqueue_head(&priv->rx_wait);

	/* Initialize slot synchronization lock */
	mutex_init(&priv->slot_sync_lock);
	priv->slot_sync_lock_initialized = true;

	INIT_DELAYED_WORK(&priv->work, spi_poll_status);

	priv->polling_interval = nrc_spi_polling_interval; /* from module param */
	priv->reset_gpio_num = -1; /* param HW reset GPIO unused by default */
	priv->power_save_gpio_allocated = false; /* GPIO resource tracking */
	priv->power_save_gpio_number = -1; /* No GPIO allocated initially */

	priv->dummy_slot = kzalloc(TX_SLOT_SIZE, GFP_KERNEL);
	if (!priv->dummy_slot) {
		ERR("dummy_slot alloc failed");
		kfree(priv);
		return NULL;
	}
	memset(priv->dummy_slot, 0xFF, TX_SLOT_SIZE);

	return priv;
}

void nrc_cspi_free(struct nrc_spi_priv *priv)
{
	/* IRQ is freed in spi_stop() function, not here to avoid double free */

	priv->spi->dev.platform_data = NULL;
	kfree(priv->dummy_slot);
	kfree(priv);
}

/* SPI probe, remove functions and device ID table moved to nrc-spi-init.c */

/* spi_driver structure moved to nrc-spi-init.c */

#ifndef NRC_SPI_USE_DT
static struct spi_board_info bi = {
	.modalias = NRC_DRIVER_NAME,
	//	.chip_select = 0,
	.mode = SPI_MODE_0,
};
#endif

#ifndef NRC_SPI_USE_DT
/*
 * Returns the new device, ERR_PTR(-EBUSY) when the chip select already has one
 * (made from a DT overlay: the driver binds to it), or another ERR_PTR when no
 * device was made.
 */
struct spi_device *nrc_create_spi_device(void)
{
	struct spi_master *master;
	struct spi_device *spi;
	struct device *dev;
	char name[32];
	int waited_ms = 0;

	/* Apply module parameters */
	bi.bus_num = nrc_spi_bus_num;
	bi.chip_select = nrc_spi_cs_num;
	bi.irq = (nrc_spi_gpio_irq >= 0 && nrc_spi_polling_interval <= 0) ?
			 gpio_to_irq(nrc_spi_gpio_irq) :
			 -1;
	bi.max_speed_hz = nrc_hifspeed;

	/*
	 * Find the spi master that our device is attached to. At boot nrc_spi
	 * can load (/etc/modules) before udev has loaded and probed the
	 * controller, and this path creates the device itself, so it needs the
	 * controller now: wait up to 5 s.
	 */
	while (!(master = spi_busnum_to_master(nrc_spi_bus_num)) && waited_ms < 5000) {
		msleep(100);
		waited_ms += 100;
	}
	if (!master) {
		ERR("Could not find spi master with the bus number %d.",
		    nrc_spi_bus_num);
		return ERR_PTR(-ENODEV);
	}
	if (waited_ms)
		INFO("spi master %d appeared after %d ms", nrc_spi_bus_num, waited_ms);

	/* Same name and check as spi_add_device(), before it logs an error */
	snprintf(name, sizeof(name), "%s.%u", dev_name(&master->dev),
		 bi.chip_select);
	dev = bus_find_device_by_name(&spi_bus_type, NULL, name);
	if (dev) {
		put_device(dev);
		spi_master_put(master);
		return ERR_PTR(-EBUSY);
	}

	/* Instantiate and add a spi device; it holds its own controller
	 * reference, so drop the one spi_busnum_to_master() returned */
	spi = spi_new_device(master, &bi);
	spi_master_put(master);
	if (!spi) {
		ERR("Failed to instantiate a new spi device.");
		return ERR_PTR(-EIO);
	}
	nrc_dbg_init(&spi->dev);
	INFO("SPI Device Created (bus_num:%d, cs_num:%u, irq_num:%d, max_speed:%u",
	     spi->controller->bus_num, NRC_SPI_CS(spi),
	     spi->irq, spi->max_speed_hz);
	return spi;
}
#endif

int nrc_hif_set_model_conf(struct nrc_hif_device *hdev, u16 chip_id)
{
	hdev->chip_id = chip_id;
	INFO("Configuration of H/W Dependent Setting : %04x", hdev->chip_id);

	/**
	 * Config List
	 * - hw_queues
	 * - wowlan_pattern_num
	 */
	switch (hdev->chip_id) {
	case 0x7292:
		hdev->hw_queues = 6;
		hdev->wowlan_pattern_num = 1;
		break;
	case 0x7394:
		hdev->hw_queues = 11;
		hdev->wowlan_pattern_num = 2;
		break;
	default:
		ERR("Unknown Newracom IEEE80211 chipset %04x", hdev->chip_id);
		return -ENODEV;
	}

	INFO("- HW_QUEUES: %d", hdev->hw_queues);
	INFO("- WoWLAN Pattern num: %d", hdev->wowlan_pattern_num);

	return 0;
}

/* Module initialization and cleanup moved to nrc-spi-init.c */

/**
 * nrc_backend_set_hal_core_refs - Set HAL core module references in backend private data
 * @hdev: pointer to struct nrc_hif_device from HAL module
 *
 * This function allows the HAL module to pass its core structures to the
 * backend module so that backend can access HAL core module data when needed.
 */
void nrc_backend_set_hal_core_refs(struct nrc_hif_device *hdev)
{
	struct nrc_spi_priv *priv;

	if (!hdev) {
		ERR("SPI: Invalid parameters: hdev=%p", hdev);
		return;
	}

	if (!hdev->priv) {
		ERR("SPI: HIF device private data is NULL");
		return;
	}

	priv = hdev->priv;

	if (priv->hdev && priv->hdev != hdev) {
		ERR("Warning - overwriting existing hdev reference (%p -> %p)",
		    priv->hdev, hdev);
	}

	priv->hdev = hdev;

	memcpy(hdev->params->power_save_gpio, nrc_power_save_gpio,
	       sizeof(nrc_power_save_gpio));
}
EXPORT_SYMBOL(nrc_backend_set_hal_core_refs);

/**
 * nrc_backend_clear_hal_core_refs - Drop the backend's reference to @hdev
 * @hdev: the HAL core's hdev, about to be freed
 *
 * Called by the HAL core right before @hdev is freed, after the HIF stop
 * freed the IRQ and stopped the threads: the poll work is the only backend
 * user left.
 */
void nrc_backend_clear_hal_core_refs(struct nrc_hif_device *hdev)
{
	struct nrc_spi_priv *priv = hdev ? hdev->priv : NULL;

	if (!priv || priv->hdev != hdev)
		return;

	cancel_delayed_work_sync(&priv->work);
	WRITE_ONCE(priv->hdev, NULL);
}
EXPORT_SYMBOL(nrc_backend_clear_hal_core_refs);

/**
 * nrc_spi_get_priv - Get global SPI private data
 *
 * Returns: SPI private data pointer or NULL if not initialized
 */
struct nrc_spi_priv *nrc_spi_get_priv(void)
{
	struct nrc_spi_priv *priv;
	unsigned long flags;

	spin_lock_irqsave(&g_spi_priv_lock, flags);
	priv = nrc_g_spi_priv;
	spin_unlock_irqrestore(&g_spi_priv_lock, flags);

	return priv;
}

/**
 * nrc_spi_get_device - Get SPI device from global private data
 *
 * Returns: SPI device pointer or NULL if not initialized
 */
struct spi_device *nrc_spi_get_device(void)
{
	struct spi_device *spi = NULL;
	unsigned long flags;

	spin_lock_irqsave(&g_spi_priv_lock, flags);
	if (nrc_g_spi_priv)
		spi = nrc_g_spi_priv->spi;
	spin_unlock_irqrestore(&g_spi_priv_lock, flags);

	return spi;
}
