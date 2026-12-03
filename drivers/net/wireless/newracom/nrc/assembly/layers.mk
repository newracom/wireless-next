# SPDX-License-Identifier: BSD-3-Clause-Clear
#
# Layer assembly: one source, fewer modules (make LAYERS=2 or LAYERS=1).
#   LAYERS=2  nrc_spi.ko (SPI backend + HAL core), nrc_wlan.ko,
#             nrc_wlan_ext.ko (WLAN_EXT=y), nrc-mcp.ko
#   LAYERS=1  nrc.ko (every layer, the WLAN extension with WLAN_EXT=y)
# Included by the top Kbuild for an external build (M=) with NRC_LAYERS set.
# Every object keeps its layer's include directory and debug prefix
# (NRC_DBG_PREFIX); NRC_DBG_MODULE names the module whose debug level and mask
# it shares.

nrc_dir := $(src)
# The WLAN extension is built unless WLAN_EXT=n (the top Makefile passes its own
# value; Kbuild run directly gets this default, as the Makefiles have)
WLAN_EXT ?= y
include $(nrc_dir)/backend/nrc_spi/objs.mk
include $(nrc_dir)/hal/nrc_core/objs.mk
include $(nrc_dir)/frontend/nrc_wlan/objs.mk
include $(nrc_dir)/frontend/nrc_mcp/objs.mk
include $(nrc_dir)/frontend/nrc_wlan/ext/objs.mk

nrc_spi_objs  := $(addprefix backend/nrc_spi/,$(NRC_SPI_OBJS))
nrc_core_objs := $(addprefix hal/nrc_core/,$(NRC_CORE_OBJS))
nrc_wlan_objs := $(addprefix frontend/nrc_wlan/,$(NRC_WLAN_OBJS))
nrc_mcp_objs  := $(addprefix frontend/nrc_mcp/,$(NRC_MCP_OBJS))
ifeq ($(WLAN_EXT),y)
nrc_ext_objs  := $(addprefix frontend/nrc_wlan/ext/,$(NRC_WLAN_EXT_OBJS))
endif

# nrc_layer_flags OBJS LAYER_PREFIX MODULE_PREFIX — per-object flags
# (Kbuild CFLAGS_<path>.o)
nrc_layer_flags = $(foreach o,$(1),$(eval CFLAGS_$(o) := -I$(nrc_dir)/$(dir $(o)) \
	-DNRC_DBG_PREFIX=$(2) -DNRC_DBG_MODULE=$(3)))

ifeq ($(NRC_LAYERS),2)
obj-m := nrc_spi.o nrc_wlan.o nrc-mcp.o
nrc_spi-y := $(nrc_spi_objs) $(nrc_core_objs) assembly/nrc-assembly.o
nrc_wlan-y := $(nrc_wlan_objs) frontend/nrc_wlan/nrc-wlan-module.o
nrc-mcp-y := $(nrc_mcp_objs) frontend/nrc_mcp/nrc-mcp-module.o
$(call nrc_layer_flags,$(nrc_spi_objs) assembly/nrc-assembly.o,nrc_spi_,nrc_spi_)
$(call nrc_layer_flags,$(nrc_core_objs),nrc_core_,nrc_spi_)
$(call nrc_layer_flags,$(nrc_wlan-y),nrc_wlan_,nrc_wlan_)
$(call nrc_layer_flags,$(nrc-mcp-y),nrc_mcp_,nrc_mcp_)
ifeq ($(WLAN_EXT),y)
obj-m += nrc_wlan_ext.o
nrc_wlan_ext-y := $(nrc_ext_objs) frontend/nrc_wlan/ext/nrc-wlan-ext-module.o
$(call nrc_layer_flags,$(nrc_wlan_ext-y),nrc_wlan_ext_,nrc_wlan_ext_)
endif
else ifeq ($(NRC_LAYERS),1)
obj-m := nrc.o
nrc-y := $(nrc_spi_objs) $(nrc_core_objs) $(nrc_wlan_objs) $(nrc_ext_objs) \
	 $(nrc_mcp_objs) assembly/nrc-assembly.o
$(call nrc_layer_flags,$(nrc_spi_objs) assembly/nrc-assembly.o,nrc_spi_,nrc_)
$(call nrc_layer_flags,$(nrc_core_objs),nrc_core_,nrc_)
$(call nrc_layer_flags,$(nrc_wlan_objs),nrc_wlan_,nrc_)
$(call nrc_layer_flags,$(nrc_ext_objs),nrc_wlan_ext_,nrc_)
$(call nrc_layer_flags,$(nrc_mcp_objs),nrc_mcp_,nrc_)
else
$(error NRC_LAYERS=$(NRC_LAYERS): use 2 or 1 (3 is the per-layer build))
endif

CFLAGS_assembly/nrc-assembly.o += -DNRC_ASSEMBLY_LAYERS=$(NRC_LAYERS)

# The extension also reads the headers of nrc_wlan, whose extension it is
$(foreach o,$(filter frontend/nrc_wlan/ext/%,$(nrc_wlan_ext-y) $(nrc_ext_objs)),\
	$(eval CFLAGS_$(o) += -I$(nrc_dir)/frontend/nrc_wlan))

# COMMON_CFLAGS (top Makefile) carries -Werror and the DEBUG/IBSS/IW_TXPOWER/
# WLAN_EXT choices. Kbuild run directly (no top Makefile): the same feature
# defaults (WLAN_EXT set above), so the layouts agree (struct nrc_vif depends on
# IW_TXPOWER); warning flags stay with the out-of-tree Makefile (a kernel build
# has CONFIG_WERROR)
ifndef COMMON_CFLAGS
IBSS ?= n
IW_TXPOWER ?= y
ifeq ($(IBSS),y)
COMMON_CFLAGS += -DCONFIG_NRC7394_IBSS=1
endif
ifeq ($(IW_TXPOWER),y)
COMMON_CFLAGS += -DCONFIG_NRC7394_IW_TXPOWER=1
endif
ifeq ($(WLAN_EXT),y)
COMMON_CFLAGS += -DCONFIG_NRC7394_WLAN_EXT=1
endif
endif
ccflags-y += -I$(nrc_dir)/common $(COMMON_CFLAGS)
include $(nrc_dir)/kbuild-branch-protection.mk
