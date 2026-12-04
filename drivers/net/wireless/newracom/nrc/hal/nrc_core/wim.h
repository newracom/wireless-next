/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

#ifndef _WIM_H_
#define _WIM_H_

#include <linux/types.h>
#include <linux/bitops.h>
#include <linux/if_ether.h>
#include <net/mac80211.h>

#include "nrc-wim-types.h"

/**
 * nrc_wim_alloc_skb - allocate a sk_buff for wim message transmission
 * @cmd: wim command (enum WIM_CMD_ID)
 * @size: wim payload size in byte (excluding wim header)
 *
 * This function allocates a sk_buff, prepends a wim header, and fills
 * a couple of wim header fields.
 *
 * Return: the skb, or NULL on allocation failure.
 */
struct sk_buff *nrc_wim_alloc_skb(u16 cmd, int size);

struct sk_buff *nrc_wim_alloc_skb_vif(struct ieee80211_vif *vif, u16 cmd,
				      int size);

/**
 * nrc_wim_response_init - initialize wim response
 * @hdev: pointer to nrc_hif_device hdev
 *
 * Return: 0 on success, -ENOMEM on failure.
 */
int nrc_wim_response_init(struct nrc_hif_device *hdev);

/**
 * nrc_wim_response_deinit - deinitialize wim response
 * @hdev: pointer to nrc_hif_device hdev
 *
 * Return: 0 on success, -EINVAL when @hdev is NULL.
 */
int nrc_wim_response_deinit(struct nrc_hif_device *hdev);

/**
 * nrc_wim_skb_add_tlv - append a TLV parameter
 * @skb: buffer to use.
 * @T: type of the parameter to add.
 * @L: length of the parameter to add.
 * @V: value of the parameter.
 *
 * This function appends a TLV parameter to @skb. If @V is non-NULL,
 * @L bytes are copied from the buffer pointed to by it. Otherwise,
 * the copy does not take place.
 *
 * Return: pointer to the first byte of V in @skb (@skb->data when @L is 0).
 */
void *nrc_wim_skb_add_tlv(struct sk_buff *skb, u16 T, u16 L, void *V);

/*
 * WLAN-specific WIM functions have been moved to frontend/nrc_wlan/nrc-wim-wlan.h:
 * - nrc_wim_wlan_change_sta, nrc_wim_wlan_hw_scan, nrc_wim_wlan_install_key,
 *   nrc_wim_wlan_ampdu_action, nrc_wim_wlan_get_tsf, nrc_wim_wlan_get, etc.
 * Core module retains only infrastructure and PS/credit functions.
 */

/* Cipher type conversion - used by hif.c for TX encryption */
enum wim_cipher_type nrc_to_wim_cipher_type(u32 cipher);

/* HIF reset functions - used by SPI callback for error recovery */
bool nrc_wim_reset_hif_tx(struct nrc_hif_device *hdev);

/* PS management */
int nrc_wim_set_ps(struct nrc_hif_device *hdev, enum NRC_PS_MODE mode,
		   u64 timeout, struct cfg80211_wowlan *wowlan);

/* WIM response handling */
int nrc_wim_response_handler(struct sk_buff *skb);
void nrc_wim_cleanup_pending_responses(struct nrc_hif_device *hdev);
void nrc_wim_handle_fw_ready(struct nrc_hif_device *hdev);
int nrc_wim_update_tx_credit(struct nrc_hif_device *hdev, struct wim *wim,
			     unsigned int len);
void nrc_wim_handle_fw_reload(void);

/* WIM request/response handling */
int nrc_wim_send_sync(struct sk_buff *skb, int timeout, bool use_mcp_path,
		      struct sk_buff **skb_resp);
int nrc_wim_send_cmd_sync(u16 cmd, int timeout, struct sk_buff **skb_resp);
int nrc_wim_send(struct sk_buff *skb, gfp_t gfp);
int nrc_wim_send_cmd(u16 cmd, gfp_t gfp);

#endif /* _WIM_H_ */
