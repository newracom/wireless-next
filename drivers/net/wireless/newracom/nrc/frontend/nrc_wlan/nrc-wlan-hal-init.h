/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN HAL Early Initialization Header
 */

#ifndef _NRC_WLAN_HAL_INIT_H_
#define _NRC_WLAN_HAL_INIT_H_

#include "nrc.h"

/* WLAN HAL Early Initialization Functions */
int nrc_wlan_hal_early_init(struct nrc_hif_device *hdev);
void nrc_wlan_hal_early_cleanup(void);

/* Network device access from WLAN layer */
struct nrc *nrc_wlan_get_nw(void);  /* Get nrc(NetWork) */
bool nrc_wlan_is_initialized(void);  /* Check if WLAN is initialized */

/* WLAN-specific initialization functions */

#endif /* _NRC_WLAN_HAL_INIT_H_ */
