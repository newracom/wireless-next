/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */
#ifndef _NRC_INIT_H_
#define _NRC_INIT_H_

#include "nrc-hif.h"

struct nrc_test_ops;
struct nrc_uart_priv;

/* HAL globals defined in nrc-hal-init.c */
extern struct nrc_hal_ops *nrc_g_hal_ops;
extern struct mutex nrc_hal_ops_mutex;
extern struct nrc *nrc_g_nw_from_wlan;
extern struct mutex nrc_nw_mutex;
extern struct nrc_hif_device *nrc_hal_hdev;

/* HIF Device Management Functions */
int nrc_hal_fw_init(struct nrc_hif_device *hdev);
int nrc_nw_start(void);
int nrc_nw_start_fusing(void);
int nrc_nw_stop(void);

/* Parameters Management Functions */
struct nrc_params *nrc_params_alloc(void);
void nrc_params_free(struct nrc_params *params);
void nrc_params_clear_names(struct nrc_params *params);

#endif
