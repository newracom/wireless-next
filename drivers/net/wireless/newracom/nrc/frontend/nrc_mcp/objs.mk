# SPDX-License-Identifier: BSD-3-Clause-Clear
# Objects of the MCP frontend layer, shared by this layer's Makefile and the
# layer assembly (assembly/layers.mk). The module registration file is not here.
NRC_MCP_OBJS := \
	nrc-netlink-driver.o \
	nrc-log.o \
	nrc-debug.o \
	nrc-mcp-callback.o \
	nrc-mcp-params.o \
	nrc-mcp-transmit.o \
	nrc-mcp-init.o
