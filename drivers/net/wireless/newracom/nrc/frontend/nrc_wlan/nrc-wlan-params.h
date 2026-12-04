/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN Module Parameters Header
 */

#ifndef _NRC_WLAN_PARAMS_H_
#define _NRC_WLAN_PARAMS_H_

#include <linux/types.h>

struct nrc;

/* ===========================================================================
 * Parameter Synchronization Functions
 * =========================================================================== */

/**
 * nrc_wlan_sync_params - Synchronize WLAN parameters to nrc structure
 * @nw: NRC device structure
 *
 * This function copies WLAN module parameters to the nrc device structure
 * so that the HAL layer can access them without direct parameter references.
 *
 * Return: 0 on success, -EINVAL or -ENOMEM on failure.
 */
int nrc_wlan_sync_params(struct nrc *nw);

/* Parameters read where they are used, so a runtime change takes effect */
/*
 * Beacon monitor during a scan (STA). 0: it keeps running and a loss found
 * during the scan is judged after it; 1: it stops for the scan, so an AP that
 * goes away while the STA keeps scanning goes unnoticed. Set and rebuild.
 */
#define NRC_DISABLE_CQM_ON_SCAN 0

/* CQM initialization and cleanup handled in MAC80211 layer */

#endif /* _NRC_WLAN_PARAMS_H_ */
