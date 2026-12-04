/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/*
 * NRC MCP Initialization Interface
 *
 * Copyright (c) 2016-2019 Newracom, Inc.
 */

#ifndef _NRC_MCP_INIT_H_
#define _NRC_MCP_INIT_H_

#include <linux/types.h>

/* Forward declarations */
struct mcp_priv;

/*
 * MCP Module Initialization Functions
 */

/**
 * nrc_mcp_get_device - Get MCP device instance
 *
 * Returns: MCP device instance or NULL if not initialized
 */
struct mcp_priv *nrc_mcp_get_device(void);

/* ===========================================================================
 * MCP Callback Functions
 * =========================================================================== */

/**
 * nrc_mcp_callback_init - Initialize MCP callback system
 *
 * Returns: 0 on success, negative error code on failure
 */
int nrc_mcp_callback_init(void);

/**
 * nrc_mcp_callback_cleanup - Cleanup MCP callback system
 */
void nrc_mcp_callback_cleanup(void);

/* ===========================================================================
 * MCP Parameter Functions
 * =========================================================================== */

/**
 * nrc_mcp_sync_params - Synchronize MCP parameters
 * @mcp: MCP device instance
 */
void nrc_mcp_sync_params(struct mcp_priv *mcp);

#endif /* _NRC_MCP_INIT_H_ */
