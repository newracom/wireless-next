/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2019 Newracom, Inc.
 *
 * NRC WLAN Netlink Interface
 *
 * This file defines the netlink communication interface for WLAN operations,
 * including WFA CAPI commands, test operations, and APF (Android Packet Filter).
 */

#ifndef _NRC_NETLINK_H_
#define _NRC_NETLINK_H_

/* Forward declarations */
struct nrc;

/* ========================================================================
 * Netlink Operation Commands
 * ======================================================================== */

/**
 * enum nrc_nl_op_cmds - Netlink operation command definitions
 * @NL_WFA_CAPI_STA_GET_INFO: Get STA information
 * @NL_WFA_CAPI_STA_SET_11N: Set 802.11n parameters
 * @NL_WFA_CAPI_SEND_ADDBA: Send ADDBA request
 * @NL_WFA_CAPI_SEND_DELBA: Send DELBA request
 * @NL_WFA_CAPI_LISTEN_INTERVAL: Configure listen interval
 * @NL_WFA_CAPI_BSS_MAX_IDLE: Configure BSS max idle
 * @NL_WFA_CAPI_BSS_MAX_IDLE_OFFSET: Configure BSS max idle offset
 * @NL_TEST_MMIC_FAILURE: Test MIC failure
 * @NL_MIC_SCAN: MIC scan operation
 * @NL_AUTO_BA_TOGGLE: Toggle automatic block ACK
 * @NL_SHELL_RUN: Run shell command
 * @NL_SHELL_RUN_SIMPLE: Run simple shell command
 * @NL_SHELL_RUN_RAW: Run raw shell command
 * @NL_CMD_RECOVERY: Trigger recovery
 * @NL_MGMT_FRAME_INJECTION: Inject management frame
 * @NL_FRAME_INJECTION: General frame injection
 * @NL_SET_IE: Set Information Element
 * @NL_SET_SAE: Set SAE parameters
 * @NL_CMD_LOG_EVENT: Log event
 * @NL_CLI_APP_GET_INFO: CLI application get info
 * @NL_CLI_APP_DRIVER: CLI application driver interface
 * @NL_HALOW_SET_DUT: Set HaLow DUT parameters
 * @NL_APF_SET_ENABLE: Enable/disable APF
 * @NL_APF_GET_ENABLE: Get APF enable status
 * @NL_APF_GET_CAPABILITIES: Get APF capabilities
 * @NL_APF_SET_PACKET_FILTER: Set packet filter
 * @NL_APF_GET_PACKET_FILTER: Get packet filter
 * @NL_CMD_DCS_SWITCH: FW asks for a DCS switch
 * @NL_CMD_UPLINK_CSA: uplink CSA heard on a relay
 * @NL_CMD_UPLINK_MOVED: uplink moved without a CSA
 * @NL_CMD_CHMGR_RELAY: a relay joined below
 *
 * NOTE: These numeric definitions must match nrcnetlink.py
 * Must match nl cmd, attr as defined by the driver.
 */
enum nrc_nl_op_cmds {
	/* WFA CAPI (Wi-Fi Alliance Certification API) Commands */
	NL_WFA_CAPI_STA_GET_INFO = 0,
	NL_WFA_CAPI_STA_SET_11N = 1,
	NL_WFA_CAPI_SEND_ADDBA = 2,
	NL_WFA_CAPI_SEND_DELBA = 3,
	NL_WFA_CAPI_LISTEN_INTERVAL = 11,
	NL_WFA_CAPI_BSS_MAX_IDLE = 12,
	NL_WFA_CAPI_BSS_MAX_IDLE_OFFSET = 13,

	/* Test and Debug Commands */
	NL_TEST_MMIC_FAILURE = 4,
	NL_MIC_SCAN = 14,
	NL_AUTO_BA_TOGGLE = 20,

	/* Shell and Management Commands */
	NL_SHELL_RUN = 5,
	NL_SHELL_RUN_SIMPLE = 8,
	NL_SHELL_RUN_RAW = 19,
	NL_CMD_RECOVERY = 15,

	/* Frame Injection and IE Management */
	NL_MGMT_FRAME_INJECTION = 6,
	NL_FRAME_INJECTION = 16,
	NL_SET_IE = 17,
	NL_SET_SAE = 18,

	/* Logging and Application Interface */
	NL_CMD_LOG_EVENT = 7,
	NL_CLI_APP_GET_INFO = 10,
	NL_CLI_APP_DRIVER = 21,

	/* HaLow (802.11ah) Specific */
	NL_HALOW_SET_DUT = 9,

	/* APF (Android Packet Filter) Commands */
	NL_APF_SET_ENABLE = 22,
	NL_APF_GET_ENABLE = 23,
	NL_APF_GET_CAPABILITIES = 24,
	NL_APF_SET_PACKET_FILTER = 25,
	NL_APF_GET_PACKET_FILTER = 26,

	/* hm chmgrd events (chmgrd.c keeps the same numbers) */
	NL_CMD_DCS_SWITCH = 27,
	NL_CMD_UPLINK_CSA = 28,
	NL_CMD_UPLINK_MOVED = 29,
	NL_CMD_CHMGR_RELAY = 30,
};

/* ========================================================================
 * Netlink Operation Attributes
 * ======================================================================== */

/**
 * enum nrc_nl_op_attrs - Netlink operation attribute definitions
 * @NL_WFA_CAPI_INTF_ID: Interface ID
 * @NL_WFA_CAPI_PARAM_NAME: Parameter name
 * @NL_WFA_CAPI_PARAM_STR_VAL: String parameter value
 * @NL_WFA_CAPI_PARAM_DESTADDR: Destination address
 * @NL_WFA_CAPI_PARAM_MCS: MCS (Modulation Coding Scheme)
 * @NL_WFA_CAPI_PARAM_TID: Traffic Identifier
 * @NL_WFA_CAPI_PARAM_SMPS: Spatial Multiplexing Power Save
 * @NL_WFA_CAPI_PARAM_STBC: Space-Time Block Coding
 * @NL_WFA_CAPI_PARAM_VENDOR1: Vendor specific parameter 1
 * @NL_WFA_CAPI_PARAM_VENDOR2: Vendor specific parameter 2
 * @NL_WFA_CAPI_PARAM_VENDOR3: Vendor specific parameter 3
 * @NL_WFA_CAPI_PARAM_RESPONSE: Response data
 * @NL_WFA_CAPI_PARAM_VIF_ID: Virtual Interface ID
 * @NL_WFA_CAPI_PARAM_BSS_MAX_IDLE: BSS maximum idle period
 * @NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET: BSS max idle offset
 * @NL_WFA_CAPI_PARAM_LISTEN_INTERVAL: Listen interval
 * @NL_SHELL_RUN_CMD: Shell command
 * @NL_SHELL_RUN_CMD_RESP: Shell command response
 * @NL_SHELL_RUN_CMD_RAW: Raw shell command
 * @NL_SHELL_RUN_CMD_RESP_RAW: Raw shell command response
 * @NL_MGMT_FRAME_INJECTION_STYPE: Management frame subtype
 * @NL_FRAME_INJECTION_BUFFER: Frame injection buffer
 * @NL_CMD_LOG_MSG: Log message
 * @NL_CMD_LOG_TYPE: Log type
 * @NL_HALOW_PARAM_NAME: HaLow parameter name
 * @NL_HALOW_PARAM_STR_VAL: HaLow string value
 * @NL_HALOW_RESPONSE: HaLow response
 * @NL_MIC_SCAN_CHANNEL_START: MIC scan start channel
 * @NL_MIC_SCAN_CHANNEL_END: MIC scan end channel
 * @NL_MIC_SCAN_CHANNEL_BITMAP: MIC scan channel bitmap
 * @NL_CMD_RECOVERY_MSG: Recovery message
 * @NL_SET_IE_EID: IE Element ID
 * @NL_SET_IE_LENGTH: IE Length
 * @NL_SET_IE_DATA: IE Data
 * @NL_SET_SAE_EID: SAE Element ID
 * @NL_SET_SAE_LENGTH: SAE Length
 * @NL_SET_SAE_DATA: SAE Data
 * @NL_AUTO_BA_ON: Auto Block ACK enable
 * @NL_CLI_APP_DRIVER_CMD: CLI driver command
 * @NL_CLI_APP_DRIVER_CMD_RESP: CLI driver command response
 * @NL_APF_PARAM_ENABLE: APF enable parameter
 * @NL_APF_PARAM_CAP: APF capability parameter
 * @NL_APF_PARAM_FILTER: APF filter parameter
 * @NL_DCS_CHANNEL: DCS target channel
 * @NL_DCS_VIF: DCS vif index
 * @NL_CSA_FREQ: CSA target frequency
 * @NL_CSA_COUNT: CSA count
 * @NL_RELAY_MAC: relay STA MAC
 * @NL_NRC_PAD: Padding for 64-bit alignment
 * @NL_WFA_CAPI_ATTR_LAST: Last attribute marker
 * @MAX_NL_WFA_CAPI_ATTR: Maximum attribute
 *
 * These attributes are used to pass parameters and data in netlink messages.
 */
enum nrc_nl_op_attrs {
	/* WFA CAPI Attributes */
	NL_WFA_CAPI_INTF_ID = 0,
	NL_WFA_CAPI_PARAM_NAME = 1,
	NL_WFA_CAPI_PARAM_STR_VAL = 2,
	NL_WFA_CAPI_PARAM_DESTADDR = 3,
	NL_WFA_CAPI_PARAM_MCS = 4,
	NL_WFA_CAPI_PARAM_TID = 5,
	NL_WFA_CAPI_PARAM_SMPS = 6,
	NL_WFA_CAPI_PARAM_STBC = 7,
	NL_WFA_CAPI_PARAM_VENDOR1 = 8,
	NL_WFA_CAPI_PARAM_VENDOR2 = 9,
	NL_WFA_CAPI_PARAM_VENDOR3 = 10,
	NL_WFA_CAPI_PARAM_RESPONSE = 11,
	NL_WFA_CAPI_PARAM_VIF_ID = 20,
	NL_WFA_CAPI_PARAM_BSS_MAX_IDLE = 21,
	NL_WFA_CAPI_PARAM_BSS_MAX_IDLE_OFFSET = 22,
	NL_WFA_CAPI_PARAM_LISTEN_INTERVAL = 23,

	/* Shell Command Attributes */
	NL_SHELL_RUN_CMD = 12,
	NL_SHELL_RUN_CMD_RESP = 13,
	NL_SHELL_RUN_CMD_RAW = 35,
	NL_SHELL_RUN_CMD_RESP_RAW = 36,

	/* Frame Injection Attributes */
	NL_MGMT_FRAME_INJECTION_STYPE = 14,
	NL_FRAME_INJECTION_BUFFER = 28,

	/* Logging Attributes */
	NL_CMD_LOG_MSG = 15,
	NL_CMD_LOG_TYPE = 16,

	/* HaLow Attributes */
	NL_HALOW_PARAM_NAME = 17,
	NL_HALOW_PARAM_STR_VAL = 18,
	NL_HALOW_RESPONSE = 19,

	/* MIC Scan Attributes */
	NL_MIC_SCAN_CHANNEL_START = 24,
	NL_MIC_SCAN_CHANNEL_END = 25,
	NL_MIC_SCAN_CHANNEL_BITMAP = 26,

	/* Recovery Attributes */
	NL_CMD_RECOVERY_MSG = 27,

	/* IE Management Attributes */
	NL_SET_IE_EID = 29,
	NL_SET_IE_LENGTH = 30,
	NL_SET_IE_DATA = 31,

	/* SAE Attributes */
	NL_SET_SAE_EID = 32,
	NL_SET_SAE_LENGTH = 33,
	NL_SET_SAE_DATA = 34,

	/* Block ACK Attributes */
	NL_AUTO_BA_ON = 37,

	/* CLI Application Attributes */
	NL_CLI_APP_DRIVER_CMD = 38,
	NL_CLI_APP_DRIVER_CMD_RESP = 39,

	/* APF (Android Packet Filter) Attributes */
	NL_APF_PARAM_ENABLE = 40,
	NL_APF_PARAM_CAP = 41,
	NL_APF_PARAM_FILTER = 42,

	/* hm chmgrd events */
	NL_DCS_CHANNEL = 43,
	NL_DCS_VIF = 44,
	NL_CSA_FREQ = 45,
	NL_CSA_COUNT = 46,
	NL_RELAY_MAC = 47,

	/* Padding and Limits */
	NL_NRC_PAD,
	NL_WFA_CAPI_ATTR_LAST,
	MAX_NL_WFA_CAPI_ATTR = NL_WFA_CAPI_ATTR_LAST - 1,
};

/* ========================================================================
 * Response Constants and Multicast Groups
 * ======================================================================== */

/* Standard response strings for WFA CAPI operations */
#define NL_WFA_CAPI_RESP_OK ("COMPLETE") /* Operation completed successfully */
#define NL_WFA_CAPI_RESP_ERR ("ERROR") /* Operation failed */
#define NL_WFA_CAPI_RESP_NONE ("NONE") /* No response available */

/* Standard response strings for HaLow operations */
#define NL_HALOW_RESP_OK ("OK") /* HaLow operation successful */
#define NL_HALOW_RESP_ERR ("ERROR") /* HaLow operation failed */
#define NL_HALOW_RESP_NOT_SUPP \
	("Not supported") /* HaLow feature not supported */

/**
 * enum nrc_nl_multicast_grp - Netlink multicast group definitions
 * @NL_MCGRP_WFA_CAPI_RESPONSE: WFA CAPI response multicast group
 * @NL_MCGRP_NRC_LOG: NRC logging multicast group
 * @NL_MCGRP_NRC_CHMGR: chmgrd requests (DCS switch, relay)
 * @NL_MCGRP_LAST: Last group marker
 *
 * These groups are used for broadcasting events and responses to multiple
 * netlink subscribers.
 */
enum nrc_nl_multicast_grp {
	NL_MCGRP_WFA_CAPI_RESPONSE,
	NL_MCGRP_NRC_LOG,
	NL_MCGRP_NRC_CHMGR,
	NL_MCGRP_LAST,
};

/* ========================================================================
 * Function Prototypes
 * ======================================================================== */

/**
 * nrc_netlink_init - Initialize NRC netlink interface
 * @nw: NRC wireless device structure
 *
 * Initializes the netlink interface for communication with userspace
 * applications and tools.
 *
 * Return: 0 on success, negative error code on failure
 */
int nrc_netlink_init(struct nrc *nw);

/**
 * nrc_netlink_exit - Cleanup NRC netlink interface
 *
 * Performs cleanup and releases resources allocated by nrc_netlink_init().
 */
void nrc_netlink_exit(void);

/**
 * nrc_netlink_rx - Send a firmware log frame to the log group
 * @nw: NRC wireless device structure
 * @skb: the log frame; freed here on every path
 * @subtype: HIF subtype of the frame
 */
void nrc_netlink_rx(struct nrc *nw, struct sk_buff *skb, u8 subtype);

/**
 * nrc_netlink_trigger_recovery - Trigger system recovery via netlink
 * @nw: NRC wireless device structure
 *
 * Sends a recovery notice to the log group.
 */
void nrc_netlink_trigger_recovery(struct nrc *nw);

/* chmgrd (nrc-chmgr group): FW DCS switch request, relay joined below */
void nrc_netlink_dcs_switch_req(struct nrc *nw, u16 channel, u16 vif);
void nrc_netlink_chmgr_relay(struct nrc *nw, const u8 *mac);

#endif /* _NRC_NETLINK_H_ */
