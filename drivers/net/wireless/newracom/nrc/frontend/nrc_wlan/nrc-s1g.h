/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef _NRC_S1G_H_
#define _NRC_S1G_H_

#include "nrc.h"
#include "nrc-country.h"
#include "nrc-wim-types.h"
#include <linux/types.h>
#if KERNEL_VERSION(5, 18, 0) > LINUX_VERSION_CODE
#include <stddef.h>
#endif

/* Supported proxy↔S1G channel list (owned by Frontend / S1G layer) */
#define NRC_BD_MAX_CH_LIST 70

struct bd_supp_param {
	uint8_t num_ch;
	uint8_t s1g_ch_index[NRC_BD_MAX_CH_LIST];
	uint16_t nons1g_ch_freq[NRC_BD_MAX_CH_LIST]; /* proxy freq MHz */
	uint16_t s1g_ch_freq[NRC_BD_MAX_CH_LIST];    /* S1G freq ×10 */
};

/*
 * Proxy map and channel list functions.
 * These update the driver-internal S1G country tables and must be called
 * on every regulatory domain change.
 */
void nrc_set_s1g_country(char *country_code);
const struct bd_supp_param *nrc_s1g_get_supp_ch_list(void);

#endif
