// SPDX-License-Identifier: BSD-3-Clause-Clear
/* Common directory headers - Debug & Trace */

#include "nrc-debug-common.h"
#include "nrc-wlan-params.h"
#include "nrc-debug.h"

/* Local module headers */
#include "nrc-s1g.h"
/* Always-available: country string and empty proxy sentinel */
static char s1g_alpha2[3] = "US"; /* default country */
static const struct s1g_proxy_map s1g_proxy_map_empty[] = {{}};


/* ---------------------------------------------------------------
 * Proxy-channel tables: always compiled (independent of S1G mode).
 * ---------------------------------------------------------------*/
static const struct s1g_proxy_map s1g_proxy_table_us[] = {
	{9025, 2412, 1, 1},    {9035, 2422, 3, 3},
	{9045, 2432, 5, 5},    {9055, 2442, 7, 7},
	{9065, 2452, 9, 9},    {9075, 2462, 11, 11},
	{9085, 5180, 13, 36},  {9095, 5185, 15, 37},
	{9105, 5190, 17, 38},  {9115, 5195, 19, 39},
	{9125, 5200, 21, 40},  {9135, 5205, 23, 41},
	{9145, 5210, 25, 42},  {9155, 5215, 27, 43},
	{9165, 5220, 29, 44},  {9175, 5225, 31, 45},
	{9185, 5230, 33, 46},  {9195, 5235, 35, 47},
	{9205, 5240, 37, 48},  {9215, 5745, 39, 149},
	{9225, 5750, 41, 150}, {9235, 5755, 43, 151},
	{9245, 5760, 45, 152}, {9255, 5500, 47, 100},
	{9265, 5520, 49, 104}, {9275, 5540, 51, 108},
	{9030, 2417, 2, 2},    {9050, 2437, 6, 6},
	{9070, 2457, 10, 10},  {9090, 5765, 14, 153},
	{9110, 5770, 18, 154}, {9130, 5775, 22, 155},
	{9150, 5780, 26, 156}, {9170, 5785, 30, 157},
	{9190, 5790, 34, 158}, {9210, 5795, 38, 159},
	{9230, 5800, 42, 160}, {9250, 5805, 46, 161},
	{9270, 5560, 50, 112}, {9060, 2447, 8, 8},
	{9100, 5810, 16, 162}, {9140, 5815, 24, 163},
	{9180, 5820, 32, 164}, {9220, 5825, 40, 165},
	{9260, 5580, 48, 116}, {9040, 5250, 128, 50},
	{9060, 5260, 132, 52}, {9080, 5270, 136, 54},
	{9100, 5280, 140, 56}, {9120, 5290, 144, 58},
	{9140, 5300, 148, 60}, {9160, 5310, 152, 62},
	{9180, 5320, 156, 64}, {9200, 5330, 160, 66},
	{9220, 5340, 164, 68}, {9240, 5350, 168, 70},
	{9260, 5360, 172, 72}, {9050, 5380, 130, 76},
	{9090, 5400, 138, 80}, {9130, 5420, 146, 84},
	{9170, 5440, 154, 88}, {9210, 5460, 162, 92},
	{9250, 5480, 170, 96}, {}};

/* JP: 11AHPC 8xx MHz (1M 847-854, 2M 847.5-853.5, 4M 848.5/852.5) then 92x MHz */
static const struct s1g_proxy_map s1g_proxy_table_jp[] = {{8470, 2412, 54, 1},
							  {8480, 2417, 56, 2},
							  {8490, 2422, 58, 3},
							  {8500, 2427, 60, 4},
							  {8510, 2432, 62, 5},
							  {8520, 2437, 64, 6},
							  {8530, 2442, 66, 7},
							  {8540, 2447, 68, 8},
							  {8475, 2452, 55, 9},
							  {8495, 2457, 59, 10},
							  {8515, 2462, 63, 11},
							  {8535, 2467, 67, 12},
							  {8485, 2472, 57, 13},
							  {8525, 5205, 65, 41},
							  {9210, 5200, 9, 40},
							  {9230, 5210, 13, 42},
							  {9240, 5215, 15, 43},
							  {9250, 5220, 17, 44},
							  {9260, 5225, 19, 45},
							  {9270, 5230, 21, 46},
							  {9235, 5180, 2, 36},
							  {9245, 5185, 4, 37},
							  {9255, 5190, 6, 38},
							  {9265, 5195, 8, 39},
							  {9245, 5235, 36, 47},
							  {9255, 5240, 38, 48},
							  {}};

/* KR S1G index per IEEE P802.11-REVmf CID 1214 (starting frequency 917.0 MHz) */
static const struct s1g_proxy_map s1g_proxy_table_k1[] = {
	{9215, 5180, 9, 36}, {9225, 5185, 11, 37}, {}};

/* TW NCC 920 MHz band (the former T2): proxy ch36-43 → 920.5-924.5 MHz */
static const struct s1g_proxy_map s1g_proxy_table_tw[] = {
	{9205, 5180, 37, 36},  {9215, 5185, 39, 37},  {9225, 5190, 41, 38},
	{9235, 5195, 43, 39},  {9245, 5200, 45, 40},  {9210, 5205, 38, 41},
	{9230, 5210, 42, 42},  {9220, 5215, 40, 43},  {}};

static const struct s1g_proxy_map s1g_proxy_table_eu[] = {{8635, 5180, 1, 36},
							  {8645, 5185, 3, 37},
							  {8655, 5190, 5, 38},
							  {8665, 5195, 7, 39},
							  {8675, 5200, 9, 40},
							  {8685, 5205, 11, 41},
							  {8695, 5210, 13, 42},
							  {8640, 5215, 2, 43},
							  {8660, 5220, 6, 44},
							  {8680, 5225, 10, 45},
							  {8650, 5230, 4, 46},
							  {8670, 5235, 8, 47},
							  {9169, 5745, 31, 149},
							  {9179, 5750, 33, 150},
							  {9189, 5755, 35, 151},
							  {}};

static const struct s1g_proxy_map s1g_proxy_table_cn[] = {
	{7555, 5180, 1, 36},   {7565, 5185, 3, 37},
	{7575, 5190, 5, 38},   {7585, 5195, 7, 39},
	{7595, 5200, 9, 40},   {7605, 5205, 11, 41},
	{7615, 5210, 13, 42},  {7625, 5215, 15, 43},
	{7635, 5220, 17, 44},  {7645, 5225, 19, 45},
	{7655, 5230, 21, 46},  {7665, 5235, 23, 47},
	{7675, 5240, 25, 48},  {7795, 5745, 16, 149},
	{7805, 5750, 18, 150}, {7815, 5755, 20, 151},
	{7825, 5760, 22, 152}, {7835, 5765, 24, 153},
	{7845, 5770, 26, 154}, {7855, 5775, 28, 155},
	{7865, 5780, 30, 156}, {7800, 5185, 2, 37},
	{7820, 5200, 6, 40},   {7840, 5215, 10, 43},
	{7860, 5230, 14, 46},  {7810, 5190, 4, 38},
	{7850, 5215, 12, 43},  {}};

static const struct s1g_proxy_map s1g_proxy_table_nz[] = {{9155, 5180, 27, 36},
							  {9165, 5185, 29, 37},
							  {9175, 5190, 31, 38},
							  {9185, 5195, 33, 39},
							  {9195, 5200, 35, 40},
							  {9205, 5205, 37, 41},
							  {9215, 5210, 39, 42},
							  {9225, 5215, 41, 43},
							  {9235, 5220, 43, 44},
							  {9245, 5225, 45, 45},
							  {9255, 5230, 47, 46},
							  {9265, 5235, 49, 47},
							  {9275, 5240, 51, 48},
							  {9170, 5765, 30, 153},
							  {9190, 5770, 34, 154},
							  {9210, 5775, 38, 155},
							  {9230, 5780, 42, 156},
							  {9250, 5785, 46, 157},
							  {9270, 5790, 50, 158},
							  {9180, 5810, 32, 162},
							  {9220, 5815, 40, 163},
							  {9260, 5820, 48, 164},
							  {}};

static const struct s1g_proxy_map s1g_proxy_table_au[] = {{9155, 5180, 27, 36},
							  {9165, 5185, 29, 37},
							  {9175, 5190, 31, 38},
							  {9185, 5195, 33, 39},
							  {9195, 5200, 35, 40},
							  {9205, 5205, 37, 41},
							  {9215, 5210, 39, 42},
							  {9225, 5215, 41, 43},
							  {9235, 5220, 43, 44},
							  {9245, 5225, 45, 45},
							  {9255, 5230, 47, 46},
							  {9265, 5235, 49, 47},
							  {9275, 5240, 51, 48},
							  {9170, 5765, 30, 153},
							  {9190, 5770, 34, 154},
							  {9210, 5775, 38, 155},
							  {9230, 5780, 42, 156},
							  {9250, 5785, 46, 157},
							  {9270, 5790, 50, 158},
							  {9180, 5810, 32, 162},
							  {9220, 5815, 40, 163},
							  {9260, 5820, 48, 164},
							  {}};

static const struct s1g_proxy_map s1g_proxy_table_k2[] = {
	{9255, 5180, 17, 36}, {9265, 5185, 19, 37}, {9275, 5190, 21, 38},
	{9285, 5195, 23, 39}, {9295, 5200, 25, 40}, {9305, 5205, 27, 41},
	{9270, 5210, 20, 42}, {9290, 5215, 24, 43}, {}};

/* SG 920 MHz band: proxy ch40-47, ch149-154 (the 866 MHz band, ch36-39, is
 * not offered) */
static const struct s1g_proxy_map s1g_proxy_table_sg[] = {
	{9175, 5200, 31, 40},  {9185, 5205, 33, 41},  {9195, 5210, 35, 42},
	{9205, 5215, 37, 43},  {9215, 5220, 39, 44},  {9225, 5225, 41, 45},
	{9235, 5230, 43, 46},  {9245, 5235, 45, 47},
	{9180, 5745, 32, 149}, {9200, 5750, 36, 150}, {9220, 5755, 40, 151},
	{9240, 5760, 44, 152}, {9190, 5765, 34, 153}, {9230, 5770, 42, 154},
	{}};


static const struct s1g_proxy_map *const s1g_proxy_map_set[NRC_CC_MAX] = {
	[NRC_CC_US] = s1g_proxy_table_us,  [NRC_CC_JP] = s1g_proxy_table_jp,
	[NRC_CC_K0] = s1g_proxy_map_empty, [NRC_CC_K1] = s1g_proxy_table_k1,
	[NRC_CC_TW] = s1g_proxy_table_tw,  [NRC_CC_EU] = s1g_proxy_table_eu,
	[NRC_CC_CN] = s1g_proxy_table_cn,  [NRC_CC_NZ] = s1g_proxy_table_nz,
	[NRC_CC_AU] = s1g_proxy_table_au,  [NRC_CC_K2] = s1g_proxy_table_k2,
	[NRC_CC_SG] = s1g_proxy_table_sg,
};

static const struct s1g_proxy_map *ptr_nrc_s1g_proxy_map = s1g_proxy_table_us;
static struct bd_supp_param g_supp_ch_list;
static bool g_supp_ch_list_ready;

static void nrc_s1g_clear_supp_ch_list(void)
{
	memset(&g_supp_ch_list, 0, sizeof(g_supp_ch_list));
	g_supp_ch_list_ready = false;
}

static void nrc_s1g_build_supp_ch_list(void)
{
	int i;

	nrc_s1g_clear_supp_ch_list();

	for (i = 0; i < NRC_BD_MAX_CH_LIST && ptr_nrc_s1g_proxy_map[i].s1g_freq;
	     i++) {
		g_supp_ch_list.s1g_ch_index[i] =
			ptr_nrc_s1g_proxy_map[i].s1g_ch_idx;
		g_supp_ch_list.nons1g_ch_freq[i] =
			ptr_nrc_s1g_proxy_map[i].proxy_freq;
		g_supp_ch_list.s1g_ch_freq[i] =
			ptr_nrc_s1g_proxy_map[i].s1g_freq;
		g_supp_ch_list.num_ch++;
	}

	g_supp_ch_list_ready = g_supp_ch_list.num_ch > 0;
}

const struct bd_supp_param *nrc_s1g_get_supp_ch_list(void)
{
	return g_supp_ch_list_ready ? &g_supp_ch_list : NULL;
}

void nrc_set_s1g_country(char *country_code)
{
	enum nrc_country_id cc_id = nrc_cc_from_alpha2(country_code);

	if (cc_id == NRC_CC_US &&
	    !(country_code[0] == 'U' && country_code[1] == 'S'))
		WARN_MAC("%s: unknown country '%c%c', using US defaults",
			 __func__, country_code[0], country_code[1]);

	/* Use normalized alpha2 (EU members → "EU", unknown → "US") */
	s1g_alpha2[0] = nrc_cc_alpha2[cc_id][0];
	s1g_alpha2[1] = nrc_cc_alpha2[cc_id][1];
	s1g_alpha2[2] = '\0';
	ptr_nrc_s1g_proxy_map = s1g_proxy_map_set[cc_id];
	nrc_s1g_build_supp_ch_list();

	DBG_MAC("%s: Country code %s, proxy channels: %d", __func__,
		country_code, g_supp_ch_list.num_ch);
}

