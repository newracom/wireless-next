# SPDX-License-Identifier: BSD-3-Clause-Clear

# Unique symbol prefix for this layer's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_mcp_

obj-$(CONFIG_NRC7394_MCP) += nrc-mcp.o

# Objects of this layer (objs.mk, shared with assembly/layers.mk)
nrc_layer_dir := $(dir $(lastword $(MAKEFILE_LIST)))
include $(nrc_layer_dir)objs.mk
nrc-mcp-y := $(NRC_MCP_OBJS) nrc-mcp-module.o
