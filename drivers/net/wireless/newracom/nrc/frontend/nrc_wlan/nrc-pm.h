/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 */


#ifndef _NRC_PM_H_
#define _NRC_PM_H_

#include "nrc.h"
#include "nrc-trx-handler.h"
#include "nrc-sta-handler.h"

void nrc_max_idle_timer_init(struct nrc_vif *i_vif);
void nrc_max_idle_ap_start(struct nrc_vif *i_vif);
void nrc_max_idle_timer_stop(struct nrc_vif *i_vif);

/* TX/RX handlers exported from nrc-pm.c */
int nrc_tx_h_sta_pm(struct nrc_trx_data *tx);
int nrc_rx_h_fixup_ps_poll_sp(struct nrc_trx_data *rx);
int nrc_tx_h_bss_max_idle_period(struct nrc_trx_data *tx);
int nrc_rx_h_bss_max_idle_period(struct nrc_trx_data *rx);

/* STA handler exported from nrc-pm.c */
int nrc_sta_h_bss_max_idle_period(struct ieee80211_hw *hw,
				  struct ieee80211_vif *vif,
				  struct ieee80211_sta *sta,
				  enum ieee80211_sta_state old_state,
				  enum ieee80211_sta_state new_state);

#endif
