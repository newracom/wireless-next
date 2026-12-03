// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

/* Linux kernel headers */
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/firmware.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-wim-types.h"

/* Local module headers */
#include "nrc-bd.h"
#include "nrc-country.h"
#include "nrc-debug.h"

/* A tx power group carries a 4-byte prefix and whole FW CH_TXPWR_INFO
 * records (index + 11 MCS levels); the FW walks length - 4 in record steps */
#define NRC_BD_REC_PREFIX_LEN	4
#define NRC_BD_TXPWR_REC_LEN	12

/*
 * nrc_cc_bd_idx - BD binary index for each country ID
 *
 * Values are fixed by the firmware binary format — do NOT change.
 * 0 means no dedicated BD entry; the driver falls back to US TX power.
 * TW reads group 15 (the former T2's, which every earlier board data already
 * fills with these NCC 920 MHz channels), not 13 (the dropped 8xx MHz plan).
 */
static const u8 nrc_cc_bd_idx[NRC_CC_MAX] = {
	[NRC_CC_US] = 1,  [NRC_CC_JP] = 2,
	[NRC_CC_K0] = 0,  [NRC_CC_K1] = 3,
	[NRC_CC_TW] = 15, [NRC_CC_EU] = 5,
	[NRC_CC_CN] = 0,  [NRC_CC_NZ] = 7,
	[NRC_CC_AU] = 8,  [NRC_CC_K2] = 9,
	[NRC_CC_SG] = 14,
};

#define NRC_BD_HEADER_LENGTH 16

static uint16_t nrc_checksum_16(uint16_t len, uint8_t *buf)
{
	uint32_t checksum = 0;
	int i = 0;

	/* Process 2 bytes at a time, then an odd trailing byte */
	while (len >= 2) {
		checksum += buf[i] + (buf[i + 1] << 8);
		len -= 2;
		i += 2;
	}
	if (len == 1)
		checksum += buf[i];

	checksum = (checksum >> 16) + checksum;

	return checksum;
}

/*
 * nrc_bd_valid - validate a board data image before nrc_check_bd keeps it
 * @bd: the image
 * @size: bytes of @bd that came from the file
 *
 * The image kept is the one parsed later, so it is validated once.
 */
static bool nrc_bd_valid(const struct BDF *bd, int size)
{
	if (size < NRC_BD_HEADER_LENGTH)
		return false;
	if (bd->total_len > size - NRC_BD_HEADER_LENGTH ||
	    bd->total_len < NRC_BD_HEADER_LENGTH)
		return false;
	return bd->checksum_data ==
	       nrc_checksum_16(bd->total_len, (uint8_t *)&bd->data[0]);
}

/*
 * SWQV-1994: board data made before the KR renumbering lists the private K1/K2
 * S1G indices (K1 1/3, K2 1..11 and 4/8). Map them to the IEEE P802.11-REVmf
 * CID 1214 ones on the selected group (a copy of the file, never the file
 * buffer), but only when the group's own checksum still matches what the file
 * says, and re-sign the group: the firmware checks it again over hw_version and
 * the channel records (_handle_bd_info) and drops the whole board data on a
 * mismatch. A group that is already CID 1214, or mixes both sets, is left as is.
 * This driver takes its channel list from s1g_proxy_table_<cc>, not from the
 * board data, so without this an old board data would leave every KR channel
 * open with no board data TX power (the firmware finds no record for the index).
 */
static void nrc_bd_kr_remap(struct wim_bd_param *bd)
{
	static const u8 k1[][2] = {{1, 9}, {3, 11}};
	static const u8 k2[][2] = {{1, 17}, {3, 19}, {5, 21}, {7, 23}, {9, 25},
				   {11, 27}, {4, 20}, {8, 24}};
	const u8 (*map)[2];
	int n, cnt, i, j, legacy = 0;
	u16 sum;

	if (bd->type == nrc_cc_bd_idx[NRC_CC_K1]) {
		map = k1;
		n = ARRAY_SIZE(k1);
	} else if (bd->type == nrc_cc_bd_idx[NRC_CC_K2]) {
		map = k2;
		n = ARRAY_SIZE(k2);
	} else {
		return;
	}

	if (bd->length < 4 || (bd->length - 4) % 12 ||
	    bd->length - 4 > WIM_MAX_BD_DATA_LEN)
		return;
	cnt = (bd->length - 4) / 12;

	/* the group as read from the file must be intact: never re-sign a bad one */
	sum = nrc_checksum_16(bd->length - 2, (uint8_t *)&bd->hw_version);
	if (sum != bd->checksum) {
		WARN_BD("KR group checksum %04x != %04x, not remapped", sum,
			bd->checksum);
		return;
	}

	for (i = 0; i < cnt; i++) {
		for (j = 0; j < n; j++) {
			if (bd->value[i * 12] == map[j][0]) {
				legacy++;
				break;
			}
		}
	}
	if (!legacy)
		return;
	if (legacy != cnt) {
		WARN_BD("KR group mixes legacy and CID 1214 indices, not remapped");
		return;
	}

	for (i = 0; i < cnt; i++) {
		for (j = 0; j < n; j++) {
			if (bd->value[i * 12] == map[j][0]) {
				bd->value[i * 12] = map[j][1];
				break;
			}
		}
	}

	sum = nrc_checksum_16(bd->length - 2, (uint8_t *)&bd->hw_version);
	INFO_BD("legacy %s indices remapped (CID 1214), checksum %04x -> %04x",
		bd->type == nrc_cc_bd_idx[NRC_CC_K1] ? "K1" : "K2", bd->checksum,
		sum);
	bd->checksum = sum;
}

struct wim_bd_param *nrc_read_bd_tx_pwr(struct nrc_hif_device *hdev,
					uint8_t *country_code)
{
	enum nrc_country_id nrc_cc;
	uint8_t cc_index;
	uint16_t len = 0;
	uint16_t glen;
	uint8_t type = 0;
	int i, j;
	const struct BDF *bd;
	struct wim_bd_param *bd_sel;
	bool check_bd_flag = false;
	bool refused = false;
	uint16_t target_version;

	if (!hdev || !country_code) {
		ERR_BD("invalid argument: hdev=%p cc=%p", hdev, country_code);
		return NULL;
	}

	/* Parse the image nrc_check_bd kept; not modified or freed here */
	if (!hdev->bd)
		return NULL;

	DBG_BD("size of bd file is %d", hdev->bd_size);

	/*
	 * KR must be resolved to K1/K2 before the alpha-2 table lookup
	 * because that decision requires the kr_band module parameter.
	 */
	if (country_code[0] == 'K' && country_code[1] == 'R')
		country_code[1] = (hdev->params->kr_band == 1) ? '1' : '2';

	nrc_cc = nrc_cc_from_alpha2(country_code);

	/* Normalize EU member codes to "EU" for firmware reporting */
	if (nrc_cc == NRC_CC_EU &&
	    !(country_code[0] == 'E' && country_code[1] == 'U')) {
		country_code[0] = 'E';
		country_code[1] = 'U';
	}

	cc_index = nrc_cc_bd_idx[nrc_cc];
	if (!cc_index) {
		/* No dedicated BD entry; fall back to US TX power */
		DBG_STATE(
			"[BD] Country (%c%c) has no BD entry; using US BD as fallback",
			country_code[0], country_code[1]);
		cc_index = nrc_cc_bd_idx[NRC_CC_US];
	}

	bd = hdev->bd;

	DBG_BD("Major %02X Minor %02X Total len %04X Num_Data_Groups %04X Checksum %04X",
	       bd->ver_major, bd->ver_minor, bd->total_len, bd->num_data_groups,
	       bd->checksum_data);

	bd_sel = kzalloc(sizeof(*bd_sel), GFP_KERNEL);
	if (!bd_sel) {
		ERR_BD("bd_sel alloc failed");
		return NULL;
	}

	target_version = hdev->fw.info.hw_version;
	if (target_version > 0x7FF)
		target_version = 0;

	for (i = 0; i < bd->num_data_groups; i++) {
		/* The 8-byte group header must lie inside total_len */
		if ((size_t)len + 4 * i + 8 > bd->total_len) {
			NRC_HAL_DROP_INC(bd_bad);
			ERR_BD("[BD] group %d header past total_len", i);
			break;
		}
		type = bd->data[len + 4 * i];
		if (type == cc_index) {
			bd_sel->type = (uint16_t)type;
			bd_sel->hw_version =
				(uint16_t)(bd->data[6 + len + 4 * i] +
					   (bd->data[7 + len + 4 * i] << 8));

			if (target_version == bd_sel->hw_version) {
				bd_sel->length =
					(uint16_t)(bd->data[2 + len + 4 * i] +
						   (bd->data[3 + len + 4 * i]
						    << 8));
				bd_sel->checksum =
					(uint16_t)(bd->data[4 + len + 4 * i] +
						   (bd->data[5 + len + 4 * i]
						    << 8));

				/* Check before subtracting: the group needs at least one
				 * whole record and must end on a record boundary.
				 * Data is length - 4 bytes (length counts checksum and
				 * hw_version). A group too big for value[] is refused,
				 * not cut: the FW checksums its full length. */
				if (bd_sel->length < NRC_BD_REC_PREFIX_LEN + NRC_BD_TXPWR_REC_LEN ||
				    (bd_sel->length - NRC_BD_REC_PREFIX_LEN) % NRC_BD_TXPWR_REC_LEN) {
					NRC_HAL_DROP_INC(bd_bad);
					ERR_BD("[BD] group %d length %u not 4 + 12n, >= 16", i,
					       bd_sel->length);
					break;
				}
				if (bd_sel->length - 4 > WIM_MAX_BD_DATA_LEN) {
					ERR_BD("[BD] country %u data (%u B) exceeds WIM_MAX_BD_DATA_LEN (%u) - refused",
					       type, bd_sel->length - 4,
					       WIM_MAX_BD_DATA_LEN);
					refused = true;
					break;
				}

				/* The bytes copied must lie inside total_len */
				if ((size_t)len + 4 * i + 8 + bd_sel->length - 4 >
				    bd->total_len) {
					NRC_HAL_DROP_INC(bd_bad);
					ERR_BD("[BD] group %d value past total_len",
					       i);
					break;
				}
				for (j = 0; j < bd_sel->length - 4 &&
					    j < WIM_MAX_BD_DATA_LEN;
				     j++)
					bd_sel->value[j] =
						bd->data[8 + len + 4 * i + j];

				check_bd_flag = true;
				DBG_BD("type %04X len %04X checksum %04X hw_ver %04X",
				       bd_sel->type, bd_sel->length,
				       bd_sel->checksum, bd_sel->hw_version);
				break;
			}
		}
		glen = (uint16_t)(bd->data[2 + len + 4 * i] +
				   (bd->data[3 + len + 4 * i] << 8));
		/* The group offset must stay inside total_len */
		if ((size_t)len + glen > bd->total_len) {
			NRC_HAL_DROP_INC(bd_bad);
			ERR_BD("[BD] group %d length past total_len", i);
			break;
		}
		len += glen;
	}

	if (check_bd_flag)
		DBG_BD("[BD] HW version matched (%u)", target_version);
	else if (!refused)
		ERR_BD("[BD] HW version not matched (%u)", target_version);

	if (check_bd_flag) {
		nrc_bd_kr_remap(bd_sel);
		return bd_sel;
	}

	kfree(bd_sel);
	return NULL;
}

/**
 * nrc_bd_free - Drop the board data image kept by nrc_check_bd
 * @hdev: HIF device
 *
 * The next nrc_check_bd() loads params->bd_name again.
 */
void nrc_bd_free(struct nrc_hif_device *hdev)
{
	kfree(hdev->bd);
	hdev->bd = NULL;
	hdev->bd_size = 0;
}

int nrc_check_bd(struct nrc_hif_device *hdev)
{
	const struct firmware *fw;
	char *buf;

	/* Load once per device; a later nw_start reuses the kept image */
	if (hdev->bd)
		return 0;

	if (request_firmware(&fw, hdev->params->bd_name, hdev->dev)) {
		ERR_BD("Failed to load board data (%s)", hdev->params->bd_name);
		return -EIO;
	}

	/* Copy, then validate the copy that will be parsed */
	buf = kmalloc(fw->size, GFP_KERNEL);
	if (!buf) {
		ERR_BD("malloc input buf error!");
		release_firmware(fw);
		return -ENOMEM;
	}
	memcpy(buf, fw->data, fw->size);
	if (!nrc_bd_valid((struct BDF *)buf, (int)fw->size)) {
		NRC_HAL_DROP_INC(bd_bad);
		ERR_BD("Invalid board data (size %zu)", fw->size);
		kfree(buf);
		release_firmware(fw);
		return -EINVAL;
	}

	/* Keep it until nrc_bd_free */
	hdev->bd_size = (int)fw->size;
	hdev->bd = (struct BDF *)buf;
	release_firmware(fw);
	return 0;
}
