/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC Module Parameters - Centralized parameter definitions
 *
 * This header defines the nrc_params structure which holds all module
 * parameters shared between frontend modules (WLAN, MCP) and the HAL core.
 */

#ifndef _NRC_PARAMS_H_
#define _NRC_PARAMS_H_

#include <linux/types.h>

/*
 * Canonical names of the files the driver requests from the firmware loader.
 * Defined once here so that the module parameter defaults and the
 * MODULE_FIRMWARE() declarations in the HAL cannot drift apart.
 *
 * Both are overridable at load time through the fw_name and bd_name module
 * parameters. MODULE_FIRMWARE() only records the expected default in .modinfo
 * for initramfs and packaging tools; it has no effect on what is loaded.
 *
 * NRC_DEFAULT_FW_NAME is deliberately not used as the fw_name default: a NULL
 * fw_name means the device boots its own firmware from flash or XIP, and
 * forcing a name would require ROM bootloader mode on every board.
 */
#define NRC_DEFAULT_FW_NAME "nrc7394_fw.bin"
#define NRC_DEFAULT_BD_NAME "nrc7394_bd.dat"

/**
 * struct nrc_params - NRC Module Parameters Structure
 *
 * This structure centralizes all module parameters that are shared
 * between different layers of the driver (frontend, HAL, backend).
 * Parameters are synchronized from individual frontend modules to this
 * structure during initialization.
 *
 * @power_save: Power save mode (0: disabled, 1: enabled)
 * @idle_mode: Idle mode enable flag
 * @sleep_duration: Deep sleep duration for non-TIM power save [start, end]
 * @ampdu_mode: AMPDU mode (0: disable, 1: manual, 2: auto)
 * @sw_enc: Encryption (0: HW, 1: SW, 2: hybrid, SW GTK and HW PTK)
 * @kr_band: Korea band when the country is KR
 *           (1: USN1 (K1), any other value, default -1: USN5 (K2))
 * @nrc_country_code: Two letter country code for firmware
 * @twt_num: Total TWT service number (0: disabled)
 * @twt_sp: TWT service period in usec
 * @twt_int: TWT wake interval in usec
 * @twt_num_in_group: Max STA number in TWT group (AP only)
 * @twt_algo: TWT scheduling algorithm (AP only, 0: Balanced, 1: FCFS)
 * @ps_pretend: Power save pretend for non-responsive STA
 * @set_duty_cycle: Duty cycle [on/off, window us, max TX time in the window us]
 * @set_cca_threshold: CCA threshold in dBm, -100 to -35 (default: -75)
 * @enable_short_bi: Enable short beacon interval
 * @enable_legacy_ack: Enable legacy ACK mode
 * @enable_beacon_bypass: Enable beacon bypass
 * @set_auth_control: Auth control [on/off, slot TU, ti_min, ti_max (scale x BI), scale 1|10]
 * @support_ch_width: Supported channel width, STA only (0: 1/2MHz, 1: 1/2/4MHz)
 * @bd_name: Board data file name
 * @macaddr: MAC address string
 * @fw_name: Firmware file name
 * @fw_update_name: Firmware update file name
 * @auto_fw_update: Auto firmware update enable
 * @flash_fw: Flash firmware enable (1: enable, 0: disable)
 * @dl_name: Downloader file name
 * @bl_name: Bootloader file name
 * @power_save_gpio: Power save GPIO configuration [gpio_num, on_value, off_value]
 * @ndp_preq: NDP probe request enable
 * @ndp_ack_1m: 1M NDP ACK enable
 * @disable_cqm: Disable Connection Quality Monitor
 * @listen_interval: Listen interval value
 * @bss_max_idle: BSS max idle period
 * @bss_max_idle_offset: BSS max idle offset
 * @skip_idle_mode: Skip idle mode
 * @extra_ps_timeout: Extra power save timeout
 * @enable_sched_scan: Enable scheduled scan
 * @loc_1m_prim_ch: 1MHz primary channel location (-1: FW default, 0-3)
 * @bw_4m_2m_prim_loc: 4M op as 2M primary, no 1M (-1: off)
 * @tx_power_control: S1G TX power control (TPC) by the FW (0: off, 1: on)
 * @mcp_priority: Enable MCP priority over WLAN TX
 * @sub_xtal_bypass: Sub-crystal oscillator block bypass enable
 * @raw: RAW (Restricted Access Window) enable
 */
struct nrc_params {
	/* Power Management */
	int power_save;
	bool idle_mode;
	int sleep_duration[2];

	/* WLAN Features */
	int ampdu_mode;
	int sw_enc;

	/* Regional Configuration */
	int kr_band;
	char *nrc_country_code;
	int support_ch_width;

	/* TWT (Target Wake Time) */
	unsigned int twt_num;
	unsigned long long twt_sp;
	unsigned long long twt_int;
	unsigned int twt_num_in_group;
	unsigned char twt_algo;

	/* RAW (Restricted Access Window) */
	bool raw;

	/* Sub-crystal oscillator bypass */
	bool sub_xtal_bypass;

	/* Advanced Configuration */
	bool ps_pretend;
	int set_duty_cycle[3];
	int set_cca_threshold;
	bool enable_short_bi;
	bool enable_legacy_ack;
	bool enable_beacon_bypass;
	int set_auth_control[5];

	/* Firmware and Board Data */
	char *bd_name;
	char *macaddr;
	char *fw_name;
	char *fw_update_name;
	bool auto_fw_update;
	int flash_fw;
	char *dl_name;
	char *bl_name;

	/* GPIO Configuration */
	int power_save_gpio[3];

	/* Channel and TX power */
	int8_t loc_1m_prim_ch;
	int8_t bw_4m_2m_prim_loc;
	bool tx_power_control;

	/* NDP Configuration */
	bool ndp_preq;
	bool ndp_ack_1m;

	/* Connection Management */
	int disable_cqm;
	int listen_interval;
	int bss_max_idle;
	int bss_max_idle_offset;
	bool skip_idle_mode;
	int extra_ps_timeout;
	bool enable_sched_scan;

	/* MCP Priority Control */
	bool mcp_priority;
};

/**
 * struct nrc_debug - NRC Debug Structure
 *
 * This structure holds debug-related state and timing information
 * shared across the driver layers.
 *
 * @g_nrc_beacon_updated: Global beacon updated flag
 * @lb_hexdump: Loopback hexdump control
 * @time_info_array: Loopback timing info array
 * @time_info_count: Number of entries in time_info_array (0 when unset)
 * @tx_time_first: First TX timestamp
 * @tx_time_last: Last TX timestamp
 * @rcv_time_first: First receive timestamp
 * @rcv_time_last: Last receive timestamp
 * @arv_time_first: First arrival time
 * @arv_time_last: Last arrival time
 */
struct nrc_debug {
	int g_nrc_beacon_updated;
	u32 lb_hexdump;
	struct lb_time_info *time_info_array;
	u32 time_info_count;

	/* Loopback timing variables */
	s64 tx_time_first;
	s64 tx_time_last;
	s64 rcv_time_first;
	s64 rcv_time_last;
	u32 arv_time_first;
	u32 arv_time_last;
};

#endif /* _NRC_PARAMS_H_ */
