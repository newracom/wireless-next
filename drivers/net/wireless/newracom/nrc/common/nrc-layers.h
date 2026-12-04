/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * Copyright (c) 2026 Newracom, Inc.
 *
 * Entry points of the layers. Each layer's module registration file calls its
 * own pair; a build that links several layers into one module calls them in
 * order (spi, core, wlan, wlan_ext, mcp) and exits in reverse. wlan_ext is
 * the extension of wlan (nrc-wlan-ext-api.h) and comes only after it. The
 * exits carry no __exit: an assembly whose init fails part way unwinds with
 * them.
 */

#ifndef _NRC_LAYERS_H_
#define _NRC_LAYERS_H_

int nrc_cspi_init(void);
void nrc_cspi_exit(void);
int nrc_core_init(void);
void nrc_core_exit(void);
int nrc_wlan_init(void);
void nrc_wlan_exit(void);
#if IS_ENABLED(CONFIG_NRC7394_WLAN_EXT)
int nrc_wlan_ext_init(void);
void nrc_wlan_ext_exit(void);
#else
static inline int nrc_wlan_ext_init(void)
{
	return 0;
}

static inline void nrc_wlan_ext_exit(void)
{
}
#endif
int nrc_mcp_init(void);
void nrc_mcp_exit(void);

#endif /* _NRC_LAYERS_H_ */
