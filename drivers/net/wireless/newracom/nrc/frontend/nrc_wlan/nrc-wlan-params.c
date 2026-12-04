// SPDX-License-Identifier: BSD-3-Clause-Clear
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN Module Parameters
 */

/* Linux kernel headers */
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/string.h>
#include <linux/ctype.h>

/* Common directory headers - Core */
#include "nrc.h"
#include "nrc-hif.h"

/* Common directory headers - Debug & Trace */
#include "nrc-debug-common.h"

/* Common directory headers - Interfaces */
#include "nrc-vendor.h"

/* Local module headers - Debug */
#include "nrc-debug.h"

/* Local module headers */
#include "nrc-twt-sched.h"
#include "nrc-wlan-params.h"
#include "nrc-wlan-ext.h"

static int flash_fw;
module_param(flash_fw, int, 0600);
MODULE_PARM_DESC(
	flash_fw,
	"Fusing Boot loader and Firmware to sflash (1: enable, 0: disable)");

static char *dl_name;
module_param(dl_name, charp, 0444);
MODULE_PARM_DESC(dl_name, "Downloader file name");

static char *bl_name;
module_param(bl_name, charp, 0444);
MODULE_PARM_DESC(bl_name, "Boot Loader file name");

/*
 * Firmware file name. Left NULL on purpose: a NULL fw_name selects flash or
 * XIP boot, where the device runs its own firmware and the host downloads
 * nothing. Setting a default here would demand ROM bootloader mode on every
 * board. The canonical name for hosts that do download is NRC_DEFAULT_FW_NAME,
 * which is what MODULE_FIRMWARE() in the HAL declares.
 */
static char *fw_name;
module_param(fw_name, charp, 0444);
MODULE_PARM_DESC(fw_name, "Firmware file name (NULL: flash/XIP boot, no download)");

static char *fw_update_name;
module_param(fw_update_name, charp, 0444);
MODULE_PARM_DESC(fw_update_name, "Firmware file name to update");

static bool auto_fw_update;
module_param(auto_fw_update, bool, 0600);
MODULE_PARM_DESC(auto_fw_update, "Rewrite the flash FW when it differs from fw_update_name (XIP boot)");

/* Board Data file name */
static char *bd_name = NRC_DEFAULT_BD_NAME;
module_param(bd_name, charp, 0600);
MODULE_PARM_DESC(bd_name, "Board Data file name");

/* MAC Address */
static char *macaddr;
module_param(macaddr, charp, 0);
MODULE_PARM_DESC(macaddr, "MAC Address");

/* ===========================================================================
 * Power Management Parameters
 * =========================================================================== */

/*
 * enable/disable the power save mode by default
 */
static int power_save;
module_param(power_save, int, 0600);
MODULE_PARM_DESC(power_save, "power save");

/*
 * enable/disable the idle mode by default
 */
static bool idle_mode;
module_param(idle_mode, bool, 0600);
MODULE_PARM_DESC(idle_mode, "idle mode");

/*
 * deepsleep duration of non-TIM mode power save
 */
static int sleep_duration[2] = {
	0,
};
module_param_array(sleep_duration, int, NULL, 0600);
MODULE_PARM_DESC(sleep_duration,
		 "deepsleep duration of non-TIM mode power save");

/* ===========================================================================
 * Connection Management Parameters
 * =========================================================================== */

/* Disable CQM (Connection Quality Monitor) */
static int disable_cqm;
module_param(disable_cqm, int, 0600);
MODULE_PARM_DESC(disable_cqm, "Disable CQM (0: enable, 1: disable)");

static bool enable_sched_scan;
module_param(enable_sched_scan, bool, 0600);
MODULE_PARM_DESC(enable_sched_scan,
		 "Enable sched scan (0: disable, 1: enable)");

/* Listen interval */
static int listen_interval = 100;
module_param(listen_interval, int, 0600);
MODULE_PARM_DESC(listen_interval, "Listen Interval");

/* BSS Max Idle */
static int bss_max_idle;
module_param(bss_max_idle, int, 0600);
MODULE_PARM_DESC(bss_max_idle, "BSS Max Idle");

/* ===========================================================================
 * WLAN Feature Parameters
 * =========================================================================== */

/* Enable short beacon interval */
static bool enable_short_bi;
module_param(enable_short_bi, bool, 0600);
MODULE_PARM_DESC(enable_short_bi, "Enable Short Beacon Interval");

/* Enable legacy ACK mode */
static bool enable_legacy_ack;
module_param(enable_legacy_ack, bool, 0600);
MODULE_PARM_DESC(enable_legacy_ack, "Enable Legacy ACK mode");

/* Enable beacon bypass */
static bool enable_beacon_bypass;
module_param(enable_beacon_bypass, bool, 0600);
MODULE_PARM_DESC(enable_beacon_bypass, "Enable Beacon Bypass");

/* Software encryption */
static int sw_enc;
module_param(sw_enc, int, 0600);
MODULE_PARM_DESC(sw_enc, "Encryption: 0 HW, 1 SW, 2 hybrid (SW GTK, HW PTK)");

/* AMPDU mode */
static int ampdu_mode = 2; /* NRC_AMPDU_AUTO */
module_param(ampdu_mode, int, 0600);
MODULE_PARM_DESC(ampdu_mode, "Set AMPDU mode");

/* ===========================================================================
 * Regional and RF Parameters
 * =========================================================================== */

/* Country code */
static char nrc_country_code[3] = "!";

/* Two letters only (stored upper case): anything else would turn the HaLow country check off. */
static int nrc_param_set_country(const char *val, const struct kernel_param *kp)
{
	char cc[3];

	if (!isalpha(val[0]) || !isalpha(val[1]) || (val[2] && val[2] != '\n'))
		return -EINVAL;
	cc[0] = toupper(val[0]);
	cc[1] = toupper(val[1]);
	cc[2] = '\0';
	return param_set_copystring(cc, kp);
}

static const struct kernel_param_ops nrc_param_ops_country = {
	.set = nrc_param_set_country,
	.get = param_get_string,
};

static struct kparam_string nrc_kps_country = {
	.maxlen = sizeof(nrc_country_code),
	.string = nrc_country_code,
};
module_param_cb(nrc_country_code, &nrc_param_ops_country, &nrc_kps_country, 0644);
MODULE_PARM_DESC(nrc_country_code, "Two letter fw country code, writable to correct it");

/* KR band specification */
static int kr_band = -1;
module_param(kr_band, int, 0600);
MODULE_PARM_DESC(kr_band, "Specify KR band (KR USN1(1) or KR USN5(2))");


/* Supported channel width */
static int support_ch_width = 1;
module_param(support_ch_width, int, 0600);
MODULE_PARM_DESC(support_ch_width,
		 "Supported CH width, STA only, not in concurrent mode (0: 1/2MHz, 1: 1/2/4MHz)");

/* CCA threshold */
static int set_cca_threshold = -75;
module_param(set_cca_threshold, int, 0600);
MODULE_PARM_DESC(set_cca_threshold,
		 "CCA threshold in dBm, -100 to -35 (default: -75; outside it the FW keeps its previous value)");

/* ===========================================================================
 * Advanced WLAN Features
 * =========================================================================== */

/* NDP Probe Request - now managed in nrc_params structure */
static bool ndp_preq;
module_param_named(ndp_preq, ndp_preq, bool, 0600);
MODULE_PARM_DESC(ndp_preq, "Enable NDP Probe Request");

/* 1M NDP ACK */
static bool ndp_ack_1m;
module_param(ndp_ack_1m, bool, 0600);
MODULE_PARM_DESC(ndp_ack_1m, "Enable 1M NDP ACK");

/* ===========================================================================
 * TWT (Target Wake Time) Parameters
 * =========================================================================== */

/* TWT service number */
static unsigned int twt_num;
module_param(twt_num, uint, 0600);
MODULE_PARM_DESC(twt_num, "Total TWT service number (default: 0, disabled)");

/* TWT service period */
static unsigned long long twt_sp;
module_param(twt_sp, ullong, 0600);
MODULE_PARM_DESC(twt_sp, "TWT service period (default: 0, usec)");

/* TWT wake interval */
static unsigned long long twt_int;
module_param(twt_int, ullong, 0600);
MODULE_PARM_DESC(twt_int, "TWT Wake Interval (default: 0, usec)");

/* TWT max STA number in group */
static unsigned int twt_num_in_group = 1;
module_param(twt_num_in_group, uint, 0600);
MODULE_PARM_DESC(twt_num_in_group, "TWT Max STA Number in a Group (only AP)");

/* TWT scheduling algorithm */
static unsigned char twt_algo;
module_param(twt_algo, byte, 0600);
MODULE_PARM_DESC(twt_algo,
		 "TWT scheduling algorithm (only AP, 0:Balanced, 1:FCFS)");

/* RAW enable (AP only) */
static bool raw;
module_param(raw, bool, 0600);
MODULE_PARM_DESC(raw, "RAW Enable (AP only)");

/* Sub-crystal oscillator block bypass enable */
static bool sub_xtal_bypass;
module_param(sub_xtal_bypass, bool, 0600);
MODULE_PARM_DESC(sub_xtal_bypass, "Set sub-crystal oscillator block bypass enable");

/* ===========================================================================
 * Advanced Configuration Arrays
 * =========================================================================== */

/* Authentication control */
static int set_auth_control[5] = {0, 0, 0, 0, 0};
module_param_array(set_auth_control, int, NULL, 0600);
MODULE_PARM_DESC(set_auth_control,
		 "Auth control: on/off (0|1), slot in TU (0-127), ti_min (0-127) and ti_max (0-255) in scale x BI, scale (1|10)");

/* Power save pretend */
static bool ps_pretend;
module_param(ps_pretend, bool, 0600);
MODULE_PARM_DESC(ps_pretend, "Power save pretend for no response STA");

/* Duty cycle control */
static int set_duty_cycle[3] = {0, 0, 0};
module_param_array(set_duty_cycle, int, NULL, 0600);
MODULE_PARM_DESC(set_duty_cycle,
		 "Duty cycle: on/off (0|1), window in us (>= 1000000), duration = max TX time in the window in us");

/* ===========================================================================
 * HAL Parameters (moved from HAL module)
 * =========================================================================== */

/* location of 1MHz primary channel (0/1/2/3, -1: FW default (2MBW:0, 4MBW:1)) */
static int loc_1m_primary_ch = -1;
module_param(loc_1m_primary_ch, int, 0600);
MODULE_PARM_DESC(loc_1m_primary_ch,
		 "1MHz primary channel location (-1: FW default, 0-1 in a 2MHz BSS, 0-3 in a 4MHz BSS)");

/* 4M op as 2M primary, forbid 1M frames (-1:off, 0:lower 2M, 1:upper 2M) */
static int bw_4m_2m_prim_loc = -1;
module_param(bw_4m_2m_prim_loc, int, 0600);
MODULE_PARM_DESC(bw_4m_2m_prim_loc, "4M op as 2M primary, no 1M (-1:off, 0:lower, 1:upper)");

/* TPC (Transmit Power Control) (0:disable 1:enable) */
static bool tx_power_control;
module_param(tx_power_control, bool, 0600);
MODULE_PARM_DESC(tx_power_control,
		 "S1G TX power control (TPC) by the FW: 0 off (default), 1 on");

/* ===========================================================================
 * Parameter Synchronization Functions
 * =========================================================================== */

/**
 * nrc_wlan_sync_params - Synchronize WLAN parameters to nrc structure
 * @nw: NRC device structure
 *
 * This function copies WLAN module parameters to the nrc params structure
 * for organized access by all layers.
 *
 * Return: 0 on success, -EINVAL or -ENOMEM on failure.
 */
int nrc_wlan_sync_params(struct nrc *nw)
{
	struct nrc_params *params;

	if (!nw || !nw->params) {
		ERR("Invalid nrc structure for parameter synchronization");
		return -EINVAL;
	}
	params = nw->params;

	params->power_save = power_save;
	params->idle_mode = idle_mode;
	params->ampdu_mode = ampdu_mode;
	params->sw_enc = sw_enc;
	params->kr_band = kr_band;
	params->nrc_country_code = nrc_country_code;
	params->twt_num = twt_num;
	params->twt_sp = twt_sp;
	params->twt_int = twt_int;
	params->twt_num_in_group = twt_num_in_group;
	params->twt_algo = twt_algo;
	params->raw = raw;
	params->sub_xtal_bypass = sub_xtal_bypass;
	params->ps_pretend = ps_pretend;
	params->set_cca_threshold = set_cca_threshold;
	params->enable_short_bi = enable_short_bi;
	params->enable_legacy_ack = enable_legacy_ack;
	params->enable_beacon_bypass = enable_beacon_bypass;
	params->support_ch_width = support_ch_width;

	/* Set bd_name only if not already set by first frontend */
	if (!params->bd_name) {
		if (bd_name) {
			params->bd_name = kstrdup(bd_name, GFP_KERNEL);
			if (!params->bd_name) {
				ERR("Failed to allocate memory for bd_name");
				return -ENOMEM;
			}
		}
	} else if (bd_name && strcmp(bd_name, params->bd_name) != 0) {
		WRN("WLAN bd_name ('%s') differs from first frontend ('%s') - using first frontend's BD",
			  bd_name, params->bd_name);
	}

	/* Set macaddr only if not already set by first frontend */
	if (!params->macaddr) {
		if (macaddr) {
			params->macaddr = kstrdup(macaddr, GFP_KERNEL);
			if (!params->macaddr) {
				ERR("Failed to allocate memory for macaddr");
				/* Clean up bd_name if macaddr allocation fails */
				if (params->bd_name) {
					kfree(params->bd_name);
					params->bd_name = NULL;
				}
				return -ENOMEM;
			}
		}
	}

	/* Set fw_name only if not already set by first frontend */
	if (!params->fw_name) {
		if (fw_name) {
			params->fw_name = kstrdup(fw_name, GFP_KERNEL);
			if (!params->fw_name) {
				ERR("Failed to allocate memory for fw_name");
				/* Clean up previously allocated strings */
				if (params->macaddr) {
					kfree(params->macaddr);
					params->macaddr = NULL;
				}
				if (params->bd_name) {
					kfree(params->bd_name);
					params->bd_name = NULL;
				}
				return -ENOMEM;
			}
		}
	} else if (fw_name && strcmp(fw_name, params->fw_name) != 0) {
		WRN("WLAN fw_name ('%s') differs from first frontend ('%s') - using first frontend's FW",
			  fw_name, params->fw_name);
	}

	/* Allocate memory for fw_update_name */
	if (fw_update_name) {
		params->fw_update_name = kstrdup(fw_update_name, GFP_KERNEL);
		if (!params->fw_update_name) {
			ERR("Failed to allocate memory for fw_update_name");
			goto cleanup_strings;
		}
	}

	params->auto_fw_update = auto_fw_update;
	params->flash_fw = flash_fw;

	/* Allocate memory for dl_name */
	if (dl_name) {
		params->dl_name = kstrdup(dl_name, GFP_KERNEL);
		if (!params->dl_name) {
			ERR("Failed to allocate memory for dl_name");
			goto cleanup_strings;
		}
	}

	/* Allocate memory for bl_name */
	if (bl_name) {
		params->bl_name = kstrdup(bl_name, GFP_KERNEL);
		if (!params->bl_name) {
			ERR("Failed to allocate memory for bl_name");
			goto cleanup_strings;
		}
	}
	params->ndp_preq = ndp_preq;
	params->ndp_ack_1m = ndp_ack_1m;
	params->disable_cqm = disable_cqm;
	params->listen_interval = listen_interval;
	params->bss_max_idle = bss_max_idle;
	/* set by the WFA CAPI netlink op; each attach starts at 0 */
	params->bss_max_idle_offset = 0;
	params->enable_sched_scan = enable_sched_scan;

	memcpy(params->sleep_duration, sleep_duration, sizeof(sleep_duration));
	memcpy(params->set_duty_cycle, set_duty_cycle, sizeof(set_duty_cycle));
	memcpy(params->set_auth_control, set_auth_control,
	       sizeof(set_auth_control));
	/* power_save_gpio is synchronized by backend module via nrc_backend_set_hal_core_refs() */

	/* out of range: FW default / off rather than a truncated value */
	if (loc_1m_primary_ch < -1 || loc_1m_primary_ch > 3 ||
	    bw_4m_2m_prim_loc < -1 || bw_4m_2m_prim_loc > 1)
		WRN("loc_1m_primary_ch %d / bw_4m_2m_prim_loc %d out of range, using -1",
		    loc_1m_primary_ch, bw_4m_2m_prim_loc);
	params->loc_1m_prim_ch =
		(loc_1m_primary_ch >= -1 && loc_1m_primary_ch <= 3) ?
			loc_1m_primary_ch : -1;
	params->bw_4m_2m_prim_loc =
		(bw_4m_2m_prim_loc >= -1 && bw_4m_2m_prim_loc <= 1) ?
			bw_4m_2m_prim_loc : -1;
	params->tx_power_control = tx_power_control;

	/* Initialize TWT scheduler if parameters are set */
	if (params->twt_sp + params->twt_num + params->twt_int != 0) {
		if (params->twt_num_in_group == 0) {
			params->twt_num_in_group = 1;
		}
		nw->twt_sched = nrc_twt_sched_init(
			nw, params->twt_sp, params->twt_num, params->twt_int,
			params->twt_num_in_group, params->twt_algo);
	} else {
		nw->twt_sched = NULL;
		/* TWT was already set to NULL in HAL */
		INFO("TWT is disabled");
	}

	/* Override with insmod parameters */
	if (params->listen_interval) {
		nw->hw->max_listen_interval = params->listen_interval;
	}
	return 0;

cleanup_strings:
	/* Clean up all allocated strings on error */
	if (params->bl_name) {
		kfree(params->bl_name);
		params->bl_name = NULL;
	}
	if (params->dl_name) {
		kfree(params->dl_name);
		params->dl_name = NULL;
	}
	if (params->fw_update_name) {
		kfree(params->fw_update_name);
		params->fw_update_name = NULL;
	}
	if (params->fw_name) {
		kfree(params->fw_name);
		params->fw_name = NULL;
	}
	if (params->macaddr) {
		kfree(params->macaddr);
		params->macaddr = NULL;
	}
	if (params->bd_name) {
		kfree(params->bd_name);
		params->bd_name = NULL;
	}
	return -ENOMEM;
}
