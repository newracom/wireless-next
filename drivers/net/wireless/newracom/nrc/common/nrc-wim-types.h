/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2016-2024 Newracom, Inc.
 *
 * NRC WIM Types - Wireless Interface Message protocol definitions
 */

#ifndef _NRC_WIM_TYPES_H_
#define _NRC_WIM_TYPES_H_

#ifndef BIT
#define BIT(x) (1 << (x))
#endif

#ifndef ETH_ALEN
#define ETH_ALEN 6
#endif

#ifndef NR_NRC_VIF
#define NR_NRC_VIF 2
#endif

#define MAX_FRAME_PKT_TLV_SIZE (256)
#define MAX_WIM_PKT_TLV_SIZE (1500)
#define WIM_HEAD_SIZE (sizeof(struct hif_hdr) + sizeof(struct wim_hdr))
#define WIM_MAX_DATA_SIZE (512)
#define WIM_MAX_TLV_SIZE (2048)
#define WIM_MAX_SIZE (WIM_HEAD_SIZE + WIM_MAX_DATA_SIZE + WIM_MAX_TLV_SIZE + 22)
#define WIM_MAX_TLV_SCAN_IE (512)

#ifndef __packed
#define __packed __attribute__((__packed__))
#endif

enum HIF_TYPE {
	HIF_TYPE_FRAME = 0,
	HIF_TYPE_WIM,
	HIF_TYPE_ND_WIM, /* No delay wim */
	HIF_TYPE_NANOPB,
	HIF_TYPE_UART_CMD,
	HIF_TYPE_SSP_READYRX,
	HIF_TYPE_SSP_PING,
	HIF_TYPE_SSP_PONG,
	HIF_TYPE_SSP_SKIP,
	HIF_TYPE_LOG,
	HIF_TYPE_LOOPBACK,
	HIF_TYPE_DUMP,
	HIF_TYPE_MAX
};

enum HIF_SUBTYPE {
	/* FRAME_SUB */
	HIF_FRAME_SUB_DATA_BE = 0,
	HIF_FRAME_SUB_DATA_BK,
	HIF_FRAME_SUB_DATA_VO,
	HIF_FRAME_SUB_DATA_VI,
	HIF_FRAME_SUB_MGMT,
	HIF_FRAME_SUB_BEACON,
	HIF_FRAME_SUB_PROBE_RESP,
	HIF_FRAME_SUB_802_3,
	HIF_FRAME_SUB_CTRL,
	HIF_FRAME_SUB_RESPONSE = 31,
	HIF_FRAME_SUB_MCP_PROTOCOL,
	HIF_FRAME_SUB_MCP_DATA,
	/* WIM_SUB */
	HIF_WIM_SUB_REQUEST = 0,
	HIF_WIM_SUB_RESPONSE,
	HIF_WIM_SUB_EVENT,
	HIF_WIM_SUB_MAX,
	/* NANOPB_SUB */
	HIF_NANOPB_SUB_REQUEST = 0,
	HIF_NANOPB_SUB_RESPONSE,
	HIF_NANOPB_SUB_EVENT,
	HIF_NANOPB_SUB_EAPOL,
	HIF_NANOPB_SUB_L2PACKET,
	HIF_NANOPB_SUB_ACTION,
	HIF_NANOPB_SUB_DATA,
	HIF_NANOPB_SUB_MAX,
	HIF_LOG_SUB_VB = 0, /*TL_VB*/
	HIF_LOG_SUB_INFO = 1, /*TL_INFO*/
	HIF_LOG_SUB_ERROR = 2, /*TL_ERR*/
	HIF_LOG_SUB_ASSERT = 3, /*TL_ASSERT*/
	HIF_LOG_SUB_NONE = 4, /*TL_NONE*/
	HIF_LOG_SUB_MAX /*TL_MAX*/

};

enum WIM_CMD_GRP {
	WIM_CMD_GRP_SYSTEM,
	WIM_CMD_GRP_MGMT,
	WIM_CMD_GRP_SCAN,
	WIM_CMD_GRP_PS,
	WIM_CMD_GRP_P2P,
	WIM_CMD_GRP_S1G,
	WIM_CMD_GRP_SEC,
	WIM_CMD_GRP_STA,
	WIM_CMD_GRP_MAX = 8
};

enum WIM_CMD_ID {
	WIM_CMD_INIT,
	WIM_CMD_START,
	WIM_CMD_STOP,
	WIM_CMD_SCAN_START,
	WIM_CMD_SCAN_STOP,
	WIM_CMD_SET_KEY,
	WIM_CMD_DISABLE_KEY,
	WIM_CMD_STA_CMD,
	WIM_CMD_SET,
	/* DON'T ADD A NEW CMD BEFORE WIM_CMD_REQ_FW !! */
	WIM_CMD_REQ_FW,
	WIM_CMD_FW_RELOAD,
	WIM_CMD_AMPDU_ACTION,
	WIM_CMD_SHELL,
	WIM_CMD_SLEEP,
	WIM_CMD_MIC_SCAN,
	WIM_CMD_KEEP_ALIVE,
	WIM_CMD_SET_IE,
	WIM_CMD_SET_SAE,
	WIM_CMD_SHELL_RAW,
	WIM_CMD_RESET_HIF_TX,
	WIM_CMD_RESET_HIF_RX,
	WIM_CMD_GET,
	WIM_CMD_GET_TX_STATS,
	WIM_CMD_SCHED_SCAN_START,
	WIM_CMD_SCHED_SCAN_STOP,
	WIM_CMD_MCP_CHAN_ID_CONTROL_H2F,
	WIM_CMD_MCP_CHAN_ID_CONTROL_F2H,
	WIM_CMD_MAX,
};

enum WIM_EVENT_ID {
	WIM_EVENT_SCAN_COMPLETED,
	WIM_EVENT_READY,
	WIM_EVENT_CREDIT_REPORT,
	WIM_EVENT_PS_READY,
	WIM_EVENT_PS_WAKEUP,
	WIM_EVENT_KEEP_ALIVE,
	WIM_EVENT_REQ_DEAUTH,
	WIM_EVENT_CSA,
	WIM_EVENT_CH_SWITCH,
	WIM_EVENT_LBT_ENABLED,
	WIM_EVENT_LBT_DISABLED,
	WIN_EVENT_CLEAN_TXQ_STA,
	WIM_EVENT_SCHED_SCAN_COMPLETED,
	WIM_EVENT_MCP_NEXT_GROUP,
	WIM_EVENT_MCP_KEEP_ALIVE,
	WIM_EVENT_MCP_SCHEDULE_REPORT,
	WIM_EVENT_MCP_IMMEDIATE_REPORT,
	WIM_EVENT_REQ_DEAUTH_BY_FORCE,
	WIM_EVENT_MCP_SLOT_PRESENCE,
	WIM_EVENT_MCP_CHANNEL_CHANGED,
	WIM_EVENT_DCS_SWITCH_REQ,	/* hm chmgr: 20 */
	WIM_EVENT_CHMGR_RELAY,
	WIM_EVENT_RF_CAL_STATUS,
	WIM_EVENT_MAX,
};

enum WIM_TLV_ID {
	WIM_TLV_SSID = 0,
	WIM_TLV_BSSID = 1,
	WIM_TLV_MACADDR = 2,
	WIM_TLV_AID = 3,
	WIM_TLV_STA_TYPE = 4,
	WIM_TLV_SCAN_PARAM = 5,
	WIM_TLV_KEY_PARAM = 6,
	WIM_TLV_STA_PARAM = 7,
	WIM_TLV_CHANNEL = 8,
	WIM_TLV_HT_MODE = 9,
	WIM_TLV_BCN_INTV = 10,
	WIM_TLV_SCAN_BAND_IE = 11,
	WIM_TLV_SCAN_PROBE_REQ_IE = 12,
	WIM_TLV_SCAN_COMMON_IE = 13,
	WIM_TLV_BEACON = 14,
	WIM_TLV_BEACON_ENABLE = 15,
	WIM_TLV_PROBE_RESP = 16,
	WIM_TLV_FIRMWARE = 17,
	WIM_TLV_PS_ENABLE = 18,
	WIM_TLV_READY = 19,
	WIM_TLV_TXQ_PARAM = 20,
	WIM_TLV_AC_CREDIT_REPORT = 21,
	WIM_TLV_MCS = 22,
	WIM_TLV_CHANNEL_WIDTH = 23,
	WIM_TLV_BASIC_RATE = 24,
	WIM_TLV_CH_BW_MCS = 25,
	WIM_TLV_CH_BW = 26,
	WIM_TLV_MCS_NSS = 27,
	WIM_TLV_BD = 28,
	WIM_TLV_TID,
	WIM_TLV_AMPDU_MODE, //30
	WIM_TLV_EXTRA_TX_INFO,
	WIM_TLV_SHORT_BCN_INTV,
	/* CB4861 */
	WIM_TLV_CAP,
	WIM_TLV_SUPPORTED_RATES,
	WIM_TLV_HT_CAP,
	WIM_TLV_PHY_MODE,
	WIM_TLV_ERP_PARAM,
	WIM_TLV_TIM_PARAM,
	WIM_TLV_SHELL_CMD,
	WIM_TLV_SHELL_RESP, //40
	WIM_TLV_MACADDR_PARAM,
	WIM_TLV_DTIM_PERIOD,
	WIM_TLV_P2P_OPPPS,
	WIM_TLV_P2P_NOA,
	WIM_TLV_SGI,
	WIM_TLV_S1G_STA_TYPE,
	WIM_TLV_AMPDU_SUPPORT,
	WIM_TLV_AMSDU_SUPPORT,
	WIM_TLV_S1G_PV1,
	WIM_TLV_COUNTRY_CODE, //50
	WIM_TLV_CH_TABLE,
	WIM_TLV_1MHZ_CTRL_RSP,
	WIM_TLV_COLOR_IND,
	WIM_TLV_S1G_TIM_MODE,
	WIM_TLV_AP_ONLY,
	WIM_TLV_SLEEP_DURATION,
	WIM_TLV_CCA_1M,
	WIM_TLV_S1G_CHANNEL,
	WIM_TLV_RTS_THRESHOLD,
	WIM_TLV_FRAME_INJECTION, //60
	WIM_TLV_IE_PARAM,
	WIM_TLV_NDP_PREQ,
	WIM_TLV_SAE_PARAM,
	WIM_TLV_DRV_INFO,
	WIM_TLV_NDP_ACK_1M, //65
	WIM_TLV_FOTA_SUPPORT,
	WIM_TLV_FOTA_ERASE,
	WIM_TLV_FOTA_CHUNK,
	WIM_TLV_FOTA_FINISH,
	WIM_TLV_FOTA_INFO, //70
	WIM_TLV_BSS_MAX_IDLE,
	WIM_TLV_SET_TXPOWER,
	WIM_TLV_LEGACY_ACK,
	WIM_TLV_BEACON_BYPASS,
	WIM_TLV_AUTH_CONTROL, //75
	WIM_TLV_HIDDEN_SSID,
	WIM_TLV_PROBE_REQ_VENDOR_IE,
	WIM_TLV_PROBE_RSP_VENDOR_IE,
	WIM_TLV_ASSOC_REQ_VENDOR_IE,
	WIM_TLV_RC_MODE,
	WIM_TLV_DEFAULT_MCS, //80
	WIM_TLV_TSF,
	WIM_TLV_TWT_REQUESTER,
	WIM_TLV_TWT_RESPONDER,
	WIM_TLV_TWT_GROUPING,
	WIM_TLV_TX_STATS_RESP,
	WIM_TLV_RETURN,
	WIM_TLV_APF_ENABLE,
	WIM_TLV_APF_VERSION,
	WIM_TLV_APF_MAXLEN,
	WIM_TLV_APF_SET_FILTER,
	WIM_TLV_APF_GET_FILTER,
	WIM_TLV_SCHED_SCAN_PARAM,
	WIM_TLV_FW_GET_INFO,
	WIM_TLV_EU_EN300_220,	/* hm: 95 */
	WIM_TLV_DCS_CHANNEL,
	WIM_TLV_STA_TXPWR,
	WIM_TLV_RF_CAL_STATUS,
	WIM_TLV_MAX,
};

enum WIM_STA_TYPE {
	WIM_STA_TYPE_NONE = 0,
	WIM_STA_TYPE_STA,
	WIM_STA_TYPE_AP,
	WIM_STA_TYPE_P2P_GO,
	WIM_STA_TYPE_P2P_GC,
	WIM_STA_TYPE_P2P_DEVICE,
	WIM_STA_TYPE_MONITOR,
	WIM_STA_TYPE_MESH_POINT,
	WIM_STA_TYPE_IBSS,
};

enum WIM_S1G_STA_TYPE {
	WIM_S1G_STA_TYPE_BOTH,
	WIM_S1G_STA_TYPE_SENSOR,
	WIM_S1G_STA_TYPE_NON_SENSOR,
};

enum WIM_AMPDU_ACTION {
	WIM_AMPDU_TX_START = 0,
	WIM_AMPDU_TX_STOP,
	WIM_AMPDU_RX_START,
	WIM_AMPDU_RX_STOP,
	WIM_AMPDU_TX_OPERATIONAL,
};

enum WIM_S1G_TIM_MODE {
	WIM_TIM_OLB = 0,
	WIM_TIM_SINGLE_AID,
	WIM_TIM_BLOCK_BMP
};

struct wim_cmd_map {
	uint16_t grp;
	uint16_t len;
};

struct wim_tlv_map {
	uint16_t type;
	uint16_t len;
};

struct hif_hdr {
	uint8_t type;
	uint8_t subtype;
	uint8_t flags;
	int8_t vifindex;
	uint16_t len;
	uint16_t tlv_len;
} __packed;

struct hif_lb_hdr {
	uint8_t type;
	uint8_t subtype;
	uint16_t count;
	uint16_t len;
	uint16_t index;
} __packed;

#define NRC_FRAME_CIPHER_NONE (0)
#define NRC_FRAME_CIPHER_CCMP (1)

struct frame_hdr {
	union {
		struct rx_flags {
			uint8_t error_mic : 1;
			uint8_t iv_stripped : 1;
			uint8_t snr : 6;
			int8_t rssi;
		} rx;
		struct tx_flags {
			uint8_t ac;
			uint8_t reserved;
		} tx;
	} flags;
	union {
		struct rx_info {
			uint16_t frequency;
		} rx;

		struct tx_info {
			uint8_t cipher;
			uint8_t tlv_len;
		} tx;
	} info;
} __packed;

enum {
	WIM_BW_1M = 0,
	WIM_BW_2M,
	WIM_BW_4M,
	WIM_BW_MAX,

	WIM_BW_8M = 3,
	WIM_BW_16M,
};

enum { WIM_S1G = 0, WIM_S1G_DUP_1M, WIM_S1G_DUP_2M };

struct sigS1g {
	union {
		struct s1g1M {
			/* sig bit pattern LSB -> MSB */
			uint32_t nsts : 2;
			/* 0=1 space time stream, 1=2 space time stream, etc. */
			uint32_t short_gi : 1;
			/* 0 for no use of short guard interval, otherwise 1 */
			uint32_t coding : 2;
			/* x0=BCC, x1=LDPC */
			uint32_t stbc : 1;
			/* 0=no spatial streams has STBC,
			 * 1=all spatial streams has STBC
			 */
			uint32_t reserved2 : 1;
			uint32_t mcs : 4;
			uint32_t aggregation : 1;
			/* 1 for aggregation */
			uint32_t length : 9;
			/* PPDU length in symbols in case of aggregation */
			/* otherwise, byte length */
			uint32_t response_ind : 2;
			/* 0=no rsp, 1=NDP rsp, 2=normal rsp, 3=long rsp */
			uint32_t smoothing : 1;
			/* 1 for recommending channel smoothing */
			uint32_t doppler : 1;
			/* 0=regular pilot tone, 1=traveling pilots */
			uint32_t ndp_ind : 1;
			/* 1 for NDP */
			uint32_t crc : 4;
			/* for TX use (CRC calulation for S1G SIGA fields) */
			uint32_t reserved1 : 2;

			uint32_t magic_code_3 : 8;
			uint32_t magic_code_2 : 8;
			uint32_t magic_code_1 : 8;
			uint32_t magic_code_0 : 8;
		} s1g1M;
		struct s1gShort {
			/* sig bit pattern LSB -> MSB */
			uint32_t reserved2 : 1;
			uint32_t stbc : 1;
			uint32_t uplink_ind : 1;
			/* set to the value of TXVECTOR
			 * parameter UPLINK_INDICATION
			 */
			uint32_t bandwidth : 2;
			/* 0:2M, 1:4M, 2:8M, 3:16M */
			uint32_t nsts : 2;
			uint32_t id : 9;
			uint32_t short_gi : 1;
			uint32_t coding : 2;
			uint32_t mcs : 4;
			uint32_t smoothing : 1;
			uint32_t reserved1 : 8;
			uint32_t aggregation : 1;
			uint32_t length : 9;
			uint32_t response_ind : 2;
			uint32_t doppler : 1;
			uint32_t ndp_ind : 1;
			uint32_t crc : 4;
			/* for TX use */
			uint32_t reserved3 : 14;
		} s1gShort;
		struct s1gLong {
			/* sig bit pattern LSB -> MSB */
			uint32_t mu_su : 1;
			uint32_t stbc : 1;
			uint32_t uplink_ind : 1;
			uint32_t bandwidth : 2;
			/* 0:2M, 1:4M, 2:8M, 3:16M */
			uint32_t nsts : 2;
			uint32_t id : 9;
			uint32_t short_gi : 1;
			uint32_t coding : 2;
			uint32_t mcs : 4;
			uint32_t smoothing : 1;
			uint32_t reserved1 : 8;
			uint32_t aggregation : 1;
			uint32_t length : 9;
			uint32_t response_ind : 2;
			uint32_t reserved3 : 1;
			uint32_t doppler : 1;
			uint32_t crc : 4;
			/* for TX use */
			uint32_t reserved2 : 14;
		} s1gLong;
	} flags;
} __packed;

struct rxInfo {
	uint32_t mpdu_length : 14;
	uint32_t center_freq : 18;
	uint32_t format : 2;
	uint32_t preamble_type : 1;
	uint32_t bandwidth : 2;
	uint32_t scrambler_or_crc : 7;
	uint32_t rcpi : 8;
	uint32_t obss_frame : 1;
	uint32_t ndp_ind : 1;
	uint32_t long_2m_ind : 1;
	uint32_t aggregation : 1;
	uint32_t error_mic : 1;
	uint32_t error_key : 1;
	uint32_t protection : 1;
	uint32_t error_length : 1;
	uint32_t error_match : 1;
	uint32_t error_crc : 1;
	uint32_t okay : 1;
	uint32_t valid : 1;
	uint32_t timestamp : 32;
	uint32_t fcs : 32;
} __packed;

struct wim_hdr {
	union {
		uint16_t cmd;
		uint16_t resp;
		uint16_t event;
	};
	uint8_t seq_no;
	uint8_t n_tlvs;
} __packed;

#define NRC_TLV_HDR_LEN (4)
struct nrc_tlv_hdr {
	uint16_t type;
	uint16_t len;
};

struct nrc_tlv_item {
	uint16_t type;
	uint16_t len;
	uint8_t value[0];
};

struct s1g_channel_table {
	char alpha2[3]; // two-letter country code
	uint16_t s1g_freq; // s1g frequency
	uint8_t s1g_freq_index; // s1g channel index
	uint8_t chan_spacing; // bandwidth
	uint8_t cca_level_type;
	uint8_t oper_class;
	int8_t offset; // for 1MHz bandwidth alignment
	int8_t primary_loc; // for 1MHz bandwidth alignment
};

struct s1g_proxy_map {
	uint16_t s1g_freq;
	uint16_t proxy_freq;
	uint8_t s1g_ch_idx;
	uint16_t proxy_ch_idx;
};

struct nrc_tlv {
	struct nrc_tlv_hdr tlv_hdr;
	union {
		struct wim_scan_param *scan_param;
		struct wim_channel_1m_param *chan_1m_param;
		struct wim_tx_queue_param *queue_param;
		struct wim_key_param *key_param;
		struct wim_channel_param *channel_param;
		struct wim_sta_param *sta_param;
		struct wim_ready_param *ready_param;
		struct wim_credit_report_param *credit_report_param;
		struct wim_channel_width_param *channel_width_param;
		struct wim_basic_rate_param *basic_rate_param;
		struct wim_ch_bw_mcs_param *ch_bw_mcs_param;
		struct wim_ch_bw_param *ch_bw_param;
		struct wim_mcs_nss_param *mcs_nss_param;
		struct frame_tx_info_param *tx_info_param;
		struct wim_tim_param *tim_param;
		struct wim_sleep_duration_param *sleep_duration_param;
		struct wim_pm_param *pm_param;
		struct wim_bd_param *bd_param;
		uint8_t *bytes_param;
		bool *bool_param;
		uint32_t *u32_param;
		uint16_t *u16_param;
		uint8_t *u8_param;
		void *pvoid;
		uint8_t param[0];
	};
} __packed;

enum WIM_SCAN_FLAG {
	WIM_SCAN_FLAG_NOCCK = BIT(1),
};

enum WIM_AID_ADDR_FLAG {
	AID_ADDR_FLAG_HAS_MACADDR = BIT(0),
	AID_ADDR_FLAG_HAS_AID = BIT(1),
};

enum WIM_CHANNEL_PARAM_TYPE {
	CHAN_NO_HT,
	CHAN_HT20,
	CHAN_HT40MINUS,
	CHAN_HT40PLUS
};

enum WIM_CHANNEL_PARAM_WIDTH {
	CH_WIDTH_20_NOHT,
	CH_WIDTH_20,
	CH_WIDTH_40,
	CH_WIDTH_80,
	CH_WIDTH_80P80,
	CH_WIDTH_160,
	CH_WIDTH_5,
	CH_WIDTH_10,
	CH_WIDTH_1,
	CH_WIDTH_2,
	CH_WIDTH_4,
	CH_WIDTH_8,
	CH_WIDTH_16,
};

struct wim_channel_param {
	uint16_t channel;
	uint8_t type;
	uint8_t width;
} __packed;

#define WIM_MAX_BD_DATA_LEN (768)
struct wim_bd_param {
	uint16_t type;
	uint16_t length;
	uint16_t checksum;
	uint16_t hw_version;
	uint8_t value[WIM_MAX_BD_DATA_LEN];
} __packed;

/* WIM_EVENT_RF_CAL_STATUS (WIM_TLV_RF_CAL_STATUS): result of the RF calibration page selection */
struct wim_rf_cal_status_param {
	uint8_t selected;	/* 1: a usable page is loaded, 0: none (TX gain forced to 0, no RF output) */
	uint8_t id;		/* channel set ID of the selection target */
	char country_code[2];	/* country code of the selection target */
} __packed;

#define WIM_MAX_SCAN_SSID (5)
#define WIM_MAX_SCAN_BSSID (2)
#define WIM_MAX_SCAN_CHANNEL (70)
#ifndef IEEE80211_MAX_SSID_LEN
#define IEEE80211_MAX_SSID_LEN (32)
#endif

#define WIM_MAX_MATCH_SET WIM_MAX_SCAN_SSID
#define WIM_MAX_SCAN_PLAN (3)

struct wim_scan_ssid {
	uint8_t ssid[IEEE80211_MAX_SSID_LEN];
	uint8_t ssid_len;
} __packed;

struct wim_scan_bssid {
	uint8_t bssid[6];
} __packed;

#define WIM_DECLARE(x)                \
	struct x {                    \
		struct nrc_tlv_hdr h; \
		struct x##_param v;   \
	} __packed

#define WIM_SYSTEM_VER_11N (1)
#define WIM_SYSTEM_VER_11AH_1ST (2)
#define WIM_SYSTEM_VER_11AH_2ND (3)
#define WIM_SYSTEM_VER_11AH_3RD (4)

enum wim_system_cap {
	WIM_SYSTEM_CAP_USF = BIT(0),
	WIM_SYSTEM_CAP_HWSEC = BIT(1),
	WIM_SYSTEM_CAP_HWSEC_OFFL = BIT(2),
	WIM_SYSTEM_CAP_CHANNEL_2G = BIT(3),
	WIM_SYSTEM_CAP_CHANNEL_5G = BIT(4),
	WIM_SYSTEM_CAP_MULTI_VIF = BIT(5),
	WIM_SYSTEM_CAP_HYBRIDSEC = BIT(6), //PTK:HW, GTK:SW
	WIM_SYSTEM_CAP_STA_TXPWR = BIT(7), //per-STA TX power cap
};

struct wim_vif_cap_param {
	uint64_t cap;
} __packed;

struct wim_cap_param {
	uint64_t cap;
	uint16_t listen_interval;
	uint16_t bss_max_idle;
	uint16_t max_vif;
	struct wim_vif_cap_param vif_caps[NR_NRC_VIF];
} __packed;

struct wim_ready_param {
	uint16_t version;
	uint16_t chip_rev_num;
	uint32_t tx_head_size;
	uint32_t rx_head_size;
	uint32_t payload_align;
	uint32_t buffer_size;
	uint8_t macaddr[NR_NRC_VIF][ETH_ALEN];
	bool has_macaddr[NR_NRC_VIF];
	uint16_t hw_version;
	struct wim_cap_param cap;
	int8_t lna_offset;
} __packed;
WIM_DECLARE(wim_ready);

struct wim_credit_report_param {
	uint8_t change_index;
	uint8_t reserved0;
	uint8_t reserved1;
	uint8_t reserved2;
	uint8_t ac[12];
} __packed;
WIM_DECLARE(wim_credit_report);

struct wim_channel_width_param {
	uint8_t chan_width;
	uint8_t prim_loc;
	uint8_t reserved[2];
} __packed;
WIM_DECLARE(wim_channel_width);

struct wim_basic_rate_param {
	uint32_t rate;
} __packed;
WIM_DECLARE(wim_basic_rate);

struct wim_ch_bw_mcs_param {
	uint8_t prim_ch_num;
	uint8_t second_ch_offset;
	uint8_t sta_channel_width;
	uint8_t reserved;
	uint32_t mcs[4];
} __packed;
WIM_DECLARE(wim_ch_bw_mcs);

struct wim_ch_bw_param {
	uint8_t prim_ch_width;
	uint8_t oper_ch_width;
	uint8_t loc_1m_prim_ch;
	uint8_t prim_ch_num;
	uint8_t center_freq;
	uint8_t mcs_10_permit;
	uint8_t mcs_min;
	uint8_t mcs_max;
	uint8_t nss;
	uint8_t reserved[3];
} __packed;
WIM_DECLARE(wim_ch_bw);

struct wim_mcs_nss_param {
	uint8_t mcs_min;
	uint8_t mcs_max;
	uint8_t nss;
	uint8_t reserved;
} __packed;
WIM_DECLARE(wim_mcs_nss);

struct frame_tx_info_param {
	uint16_t aid;
	uint8_t use_rts : 1;
	uint8_t use_11b_protection : 1;
	uint8_t short_preamble : 1;
	uint8_t ampdu : 1;
	uint8_t after_dtim : 1;
	uint8_t no_ack : 1;
	uint8_t eosp : 1;
	uint8_t inject : 1;
	uint16_t reserved0 : 8;
	uint32_t reserved1;
} __packed;
WIM_DECLARE(frame_tx_info);

struct wim_sleep_duration_param {
	uint32_t sleep_ms;
} __packed;
WIM_DECLARE(wim_sleep_duration);

/* This must be matched with retention size in nrc_ps_api.h */
#define WOWLAN_PATTER_SIZE 48

/**
 * struct wowlan_pattern - packet pattern
 * @offset: packet offset (in bytes)
 * @mask_len: length of mask (in bytes)
 * @pattern_len: length of pattern (in bytes)
 * @mask: bitmask where to match pattern and where to ignore bytes,
 *  one bit per byte, in same format as nl80211
 * @pattern: bytes to match where bitmask is 1
 */
struct wowlan_pattern {
	uint16_t offset : 6;
	uint16_t mask_len : 4;
	uint16_t pattern_len : 6;
	uint8_t mask[WOWLAN_PATTER_SIZE / 8];
	uint8_t pattern[WOWLAN_PATTER_SIZE];
} __packed;

struct wim_pm_param {
	uint8_t ps_mode;
	uint8_t ps_enable;
	uint16_t ps_wakeup_pin;
	bool ps_wakeup_high;
	uint64_t ps_duration;
	uint32_t ps_timeout;
	uint8_t wowlan_wakeup_host_pin;
	uint8_t wowlan_enable_any;
	uint8_t wowlan_enable_magicpacket;
	uint8_t wowlan_enable_disconnect;
	uint8_t wowlan_n_patterns;
	struct wowlan_pattern wp[2];
} __packed;
WIM_DECLARE(wim_pm);

struct wim_drv_info_param {
	uint32_t boot_mode : 1;
	uint32_t cqm_off : 1;
	uint32_t sw_enc : 2; //0: HW 1: SW 2:HYBRID
	uint32_t bitmap_encoding : 1;
	uint32_t reverse_scrambler : 1;
	uint32_t kern_ver : 12;
	uint32_t supported_ch_width : 2;
	uint32_t ps_pretend_flag : 1;
	uint32_t sub_xtal_bypass : 1;
	uint32_t reserved : 9;
	uint32_t raw : 1;
	uint32_t vendor_oui;
	uint32_t deepsleep_gpio_dir;
	uint32_t deepsleep_gpio_out;
	uint32_t deepsleep_gpio_pullup;
	bool duty_cycle_enable;
	uint32_t duty_cycle_window;
	uint32_t duty_cycle_duration;
	int8_t cca_threshold;
	uint64_t twt_wake_interval;
	bool auth_control_enable;
	uint8_t auth_control_slot;
	uint8_t auth_control_ti_min;
	uint8_t auth_control_ti_max;
	uint8_t band_sel_gpio_num;
	bool band_sel_gpio_polarity;
	int8_t loc_1m_prim_ch;
	int8_t bw_4m_2m_prim_loc;	/* -1: off */
	bool tx_power_control;
} __packed;
WIM_DECLARE(wim_drv_info);

#define WIM_SCAN_PARAM_FLAG_NO_CCK (BIT(0))
#define WIM_SCAN_PARAM_FLAG_HT (BIT(1))
#define WIM_SCAN_PARAM_FLAG_WMM (BIT(2))
#define WIM_SCAN_PARAM_FLAG_DS (BIT(3))

enum wim_ENCDEC_type {
	WIM_ENCDEC_HW = 0,
	WIM_ENCDEC_SW = 1,
	WIM_ENCDEC_HYBRID = 2,
};

struct wim_channel_1m_param {
	int channel_start;
	int channel_end;
	uint32_t cca_bitmap;
} __packed;
WIM_DECLARE(wim_channel_1m);

struct wim_scan_channel {
	uint16_t freq;
	struct wim_channel_width_param width;
};

struct wim_scan_preq_ies {
	uint8_t ies_len;
	uint8_t *ies;
} __packed;

struct wim_scan_param {
	uint8_t mac_addr[6];
	uint8_t mac_addr_mask[6];
	uint32_t rate;
	uint32_t scan_flag;
	uint8_t n_ssids;
	uint8_t n_bssids;
	uint8_t n_channels;
	struct wim_scan_ssid ssid[WIM_MAX_SCAN_SSID];
	struct wim_scan_bssid bssid[WIM_MAX_SCAN_BSSID];
	uint16_t channel[WIM_MAX_SCAN_CHANNEL];
	struct wim_scan_channel s1g_channel[WIM_MAX_SCAN_CHANNEL];
	struct wim_scan_preq_ies preq_ies;
} __packed;

struct wim_scan_match {
	struct wim_scan_ssid ssid;
	struct wim_scan_bssid bssid;
	int8_t rssi_thold;
} __packed;

struct wim_scan_plan {
	uint32_t interval;
	uint32_t iterations;
} __packed;

struct wim_sched_scan_param {
	int8_t min_rssi_thold;
	uint32_t delay;
	uint8_t n_match_sets;
	uint8_t n_scan_plans;
	struct wim_scan_match match_sets[WIM_MAX_MATCH_SET];
	struct wim_scan_plan scan_plans[WIM_MAX_SCAN_PLAN];
} __packed;

enum wim_cipher_type {
	WIM_CIPHER_TYPE_INVALID = -1,
	WIM_CIPHER_TYPE_WEP40 = 0,
	WIM_CIPHER_TYPE_WEP104 = 1,
	WIM_CIPHER_TYPE_TKIP = 2,
	WIM_CIPHER_TYPE_CCMP = 3,
	WIM_CIPHER_TYPE_CCMP_256 = 3,
	WIM_CIPHER_TYPE_WAPI = 4,
	WIM_CIPHER_TYPE_NONE = 5,
	WIM_CIPHER_TYPE_BIP = 6,
};

#define WIM_KEY_MAX_LEN (32)
#define WIM_KEY_MAX_INDEX (4)

#define WIM_KEY_FLAG_PAIRWISE BIT(0)
#define WIM_KEY_FLAG_GROUP BIT(1)
#define WIM_KEY_FLAG_IGROUP BIT(2)
/*
 * The host owns the TX PN of this key: it gives each MPDU WIM_HOST_PN_STRIDE
 * PNs and writes the first in the CCMP header. The target keeps that PN and
 * gives fragment n of the MPDU PN + n, so the PN survives a target restart.
 */
#define WIM_KEY_FLAG_HOST_PN BIT(3)
#define WIM_HOST_PN_STRIDE 8

struct wim_key_param {
	uint8_t cipher_type;
	uint8_t key_index;
	uint8_t mac_addr[6];
	uint16_t aid;
	uint32_t key_flags;
	uint32_t key_len;
	uint8_t key[WIM_KEY_MAX_LEN];
};

enum wim_sta_cmd {
	WIM_STA_CMD_ADD = 0,
	WIM_STA_CMD_REMOVE,
	WIM_STA_CMD_NOTIFY,
	WIM_STA_CMD_STATE_NOTEXIST,
	WIM_STA_CMD_STATE_NONE,
	WIM_STA_CMD_STATE_AUTH,
	WIM_STA_CMD_STATE_ASSOC,
	WIM_STA_CMD_STATE_AUTHORIZED,
};

struct wim_sta_param {
	uint8_t cmd;
	uint8_t addr[6];
	uint8_t sleep; /*0: awake, 1: sleep*/
	uint16_t aid;
	uint32_t flags;
};

struct wim_sta_txpwr_param {
	uint8_t addr[6];
	uint8_t txpwr;	/* dBm, 0: no limit */
	uint8_t reserved;
};

#define INFO_ELEMENT_MAX_LENGTH 255
struct wim_set_ie_param {
	uint16_t eid;
	uint8_t length;
	uint8_t data[INFO_ELEMENT_MAX_LENGTH];
};

#define SET_SAE_MAX_LENGTH 515
struct wim_set_sae_param {
	uint16_t eid;
	uint16_t length;
	uint8_t data[SET_SAE_MAX_LENGTH];
};

struct wim_tx_queue_param {
	uint8_t ac;
	uint16_t txop;
	uint16_t cw_min;
	uint16_t cw_max;
	uint8_t aifsn; /* aifs or aifsn? */
	uint8_t acm;
	uint8_t uapsd;
	uint8_t sta_type; /* 0: both, 1: sensor, 2: non-sensor */
	uint8_t rvd;
} __packed;

struct wim_tim_param {
	uint16_t aid;
	bool set;
};

struct wim_erp_param {
	uint8_t use_11b_protection;
	uint8_t use_short_preamble;
	uint8_t use_short_slot;
} __packed;
WIM_DECLARE(wim_erp);

#define FRAME_PKT_N_TLV_MAX (1)
struct frame_pkt {
	struct hif_hdr _hif_hdr;
	struct frame_hdr _frame_hdr;
	uint8_t *frame;
};

#define WIM_PKT_N_TLV_MAX (10)
struct wim_pkt {
	struct hif_hdr _hif_hdr;
	struct wim_hdr _wim_hdr;
	struct nrc_tlv tlvs[WIM_PKT_N_TLV_MAX];
};

struct wim_addr_param {
	bool enable; /*0: awake, 1: sleep*/
	bool p2p; /*0: non-p2p, 1: p2p*/
	uint8_t addr[6];
};

struct wim_noa_param {
	uint8_t index;
	uint8_t count; /*how many absence period be scheduled*/
	uint32_t start_time; /*Start Time of first absence period*/
	uint32_t interval; /*time between consecutive absence periods*/
	uint32_t duration; /*length of each absence period*/
};

struct wim_fw_info_param {
	uint32_t version;
	uint32_t length;
	uint32_t crc;
};

enum WIM_S1G_CHANNEL_FLAGS {
	/* Recommended not to use MCS10 */
	WIM_S1G_CHANNEL_FLAG_MCS10_NOT_RECOMMENDED = BIT(2),
};

enum WIM_TXPWR_TYPE {
	TXPWR_AUTO = 0,
	TXPWR_LIMIT,
	TXPWR_FIXED,
};

/* WIM Core Structures (moved from hal/nrc_core/wim.h) */
struct wim {
	union {
		u16 cmd;
		u16 resp;
		u16 event;
	};
	u8 seqno;
	u8 n_tlvs;
	u8 payload[0];
} __packed;

struct wim_tlv {
	u16 t;
	u16 l;
	u8 v[0];
} __packed;

/*
 * nrc_wim_tlv_get - copy one received TLV's value into a fixed destination
 * @tlv: TLV inside a received buffer
 * @end: first byte past that buffer
 * @type: expected TLV type
 * @dst: destination
 * @dst_len: size of @dst
 *
 * The firmware sets tlv->l, so it is checked before it is used: the TLV
 * header and value must lie inside the buffer and the value must fit @dst.
 * Returns true after copying tlv->l bytes; otherwise copies nothing and
 * returns false (an oversize or truncated TLV is dropped, not clamped).
 */
static inline bool nrc_wim_tlv_get(const struct wim_tlv *tlv, const void *end,
				   u16 type, void *dst, size_t dst_len)
{
	const u8 *p = (const u8 *)tlv;
	const u8 *e = (const u8 *)end;
	size_t room;

	// The header must be inside the buffer before t or l is read
	if (p > e || (size_t)(e - p) < sizeof(*tlv))
		return false;
	room = (size_t)(e - p) - sizeof(*tlv);

	// Type, then the length against both the buffer and the destination
	if (tlv->t != type || tlv->l > room || tlv->l > dst_len)
		return false;

	memcpy(dst, tlv->v, tlv->l);
	return true;
}

/*
 * Count and report one rejected TLV: the expected type, the destination size
 * and the bytes left from the TLV header (including that header)
 */
#define nrc_wim_tlv_reject(cnt, tlv, end, type, dst_len) do {		\
	atomic_inc(cnt);						\
	pr_warn_ratelimited("nrc: WIM TLV %u rejected (dst %zu, room incl hdr %td)\n", \
			    (unsigned int)(type), (size_t)(dst_len),	\
			    (const u8 *)(end) - (const u8 *)(tlv));	\
} while (0)

/*
 * nrc_wim_tlv_get_exact - nrc_wim_tlv_get() for a fixed-size value
 *
 * A fixed-size field (TSF, a flag, a version, a return code, the FW info
 * record) is only valid when the firmware sent all of it, so tlv->l must
 * equal @dst_len; a shorter value is rejected rather than left partially
 * filled. Variable-length values keep nrc_wim_tlv_get() (tlv->l <= @dst_len).
 */
static inline bool nrc_wim_tlv_get_exact(const struct wim_tlv *tlv,
					 const void *end, u16 type, void *dst,
					 size_t dst_len)
{
	const u8 *p = (const u8 *)tlv;
	const u8 *e = (const u8 *)end;

	// tlv->l is read only once the header is known to be inside the buffer
	if (p > e || (size_t)(e - p) < sizeof(*tlv) || tlv->l != dst_len)
		return false;
	return nrc_wim_tlv_get(tlv, end, type, dst, dst_len);
}

/* nrc_wim_tlv_get_exact() that also counts and logs a rejected TLV in @cnt */
#define nrc_wim_tlv_get_exact_cnt(cnt, tlv, end, type, dst, dst_len) ({	\
	bool __ok = nrc_wim_tlv_get_exact(tlv, end, type, dst, dst_len);	\
	if (!__ok)							\
		nrc_wim_tlv_reject(cnt, tlv, end, type, dst_len);	\
	__ok; })

/* wim_credit_report is already defined by WIM_DECLARE macro above */

#define tlv_len(l) (sizeof(struct wim_tlv) + (l))

#endif /* _NRC_WIM_TYPES_H_ */
