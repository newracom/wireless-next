// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC SPI Callback Implementation
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/skbuff.h>
#include <linux/srcu.h>

/* Common directory headers */
#include "nrc-hif.h"
#include "nrc-backend-hif-callback.h"
#include "nrc-debug-common.h"

/*
 * The HAL's event callback. Dispatch runs it inside an SRCU read section and
 * unregistering waits for that section to end, so once
 * nrc_spi_unregister_callback() returns no call into the HAL is in flight
 * and the HAL may tear down what its callback uses. The callback may sleep.
 */
static int (__rcu *spi_callback)(struct nrc_spi_event_data *event);
static DEFINE_MUTEX(spi_callback_lock); /* serialises (un)registration */
DEFINE_STATIC_SRCU(spi_callback_srcu);

/**
 * nrc_spi_register_callback - Register HAL callback function
 * @callback: Callback function to register
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_spi_register_callback(nrc_spi_callback_fn callback)
{
	if (!callback) {
		DBG_HIF("Invalid callback function");
		return -EINVAL;
	}

	mutex_lock(&spi_callback_lock);

	if (rcu_access_pointer(spi_callback)) {
		mutex_unlock(&spi_callback_lock);
		DBG_HIF("Callback already registered");
		return -EBUSY;
	}

	rcu_assign_pointer(spi_callback, callback);

	mutex_unlock(&spi_callback_lock);

	DBG_HIF("SPI callback registered successfully");
	return 0;
}
EXPORT_SYMBOL(nrc_spi_register_callback);

/**
 * nrc_spi_unregister_callback - Unregister HAL callback function
 *
 * Waits for a dispatch still running the callback. Must not be called from
 * the callback itself.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_spi_unregister_callback(void)
{
	mutex_lock(&spi_callback_lock);

	if (!rcu_access_pointer(spi_callback)) {
		mutex_unlock(&spi_callback_lock);
		DBG_HIF("No callback registered");
		return -ENOENT;
	}

	RCU_INIT_POINTER(spi_callback, NULL);

	mutex_unlock(&spi_callback_lock);

	synchronize_srcu(&spi_callback_srcu);

	DBG_HIF("SPI callback unregistered successfully");
	return 0;
}
EXPORT_SYMBOL(nrc_spi_unregister_callback);

/*
 * An RX frame hands its skb to the HAL with the event. With no HAL callback
 * (not loaded, or on its way out) nobody else frees it. The HIF device may
 * be going away with the HAL, so the frame is not counted against it.
 */
static void nrc_spi_drop_event_skb(struct nrc_spi_event_data *event)
{
	struct sk_buff *skb = event->data;

	if (event->type != NRC_BACKEND_EVT_RX_READY || !skb)
		return;

	/* no HIF device: the type is not counted */
	NRC_SKB_TRACK_FREE(NULL, skb, 0, true, false);
}

/**
 * nrc_spi_trigger_event - Trigger registered callback with event data
 * @event: Event data to pass to callback
 *
 * Process context only: the callback may sleep.
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_spi_trigger_event(struct nrc_spi_event_data *event)
{
	nrc_spi_callback_fn callback;
	int ret, idx;

	might_sleep();

	if (!event) {
		DBG_HIF("Invalid event data");
		return -EINVAL;
	}

	idx = srcu_read_lock(&spi_callback_srcu);

	callback = srcu_dereference(spi_callback, &spi_callback_srcu);
	if (callback) {
		/* the HAL logs its failures, except an event with no frontend */
		ret = callback(event);
	} else {
		ERR_BUS("No callback registered for event type %d",
			event->type);
		nrc_spi_drop_event_skb(event);
		ret = -ENOENT;
	}

	srcu_read_unlock(&spi_callback_srcu, idx);

	return ret;
}
