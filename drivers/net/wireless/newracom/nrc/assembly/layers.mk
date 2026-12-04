# SPDX-License-Identifier: BSD-3-Clause-Clear
#
# Layer assembly: one source, fewer modules (Kconfig NRC7394_LAYERS_2 or
# NRC7394_LAYERS_1).
#   NRC7394_LAYERS_2  nrc_spi.ko (SPI backend + HAL core), nrc_wlan.ko,
#                     nrc_wlan_ext.ko (NRC7394_WLAN_EXT), nrc-mcp.ko
#                     (NRC7394_MCP)
#   NRC7394_LAYERS_1  nrc.ko (every layer and the MCP frontend, the WLAN
#                     extension with NRC7394_WLAN_EXT)
# Included by the top Makefile when one of them is set.
# Every object keeps its layer's include directory and debug prefix
# (NRC_DBG_PREFIX); NRC_DBG_MODULE names the module whose debug level and mask
# it shares.

# The source directory: $(src) is absolute in an external build and, before
# Linux 6.10, relative to $(srctree) in a kernel build
nrc_dir := $(if $(filter /%,$(src)),$(src),$(srctree)/$(src))
include $(nrc_dir)/backend/nrc_spi/objs.mk
include $(nrc_dir)/hal/nrc_core/objs.mk
include $(nrc_dir)/frontend/nrc_wlan/objs.mk
include $(nrc_dir)/frontend/nrc_mcp/objs.mk
include $(nrc_dir)/frontend/nrc_wlan/ext/objs.mk

nrc_spi_objs  := $(addprefix backend/nrc_spi/,$(NRC_SPI_OBJS))
nrc_core_objs := $(addprefix hal/nrc_core/,$(NRC_CORE_OBJS))
nrc_wlan_objs := $(addprefix frontend/nrc_wlan/,$(NRC_WLAN_OBJS))
nrc_mcp_objs  := $(addprefix frontend/nrc_mcp/,$(NRC_MCP_OBJS))
ifneq ($(CONFIG_NRC7394_WLAN_EXT),)
nrc_ext_objs  := $(addprefix frontend/nrc_wlan/ext/,$(NRC_WLAN_EXT_OBJS))
endif

# nrc_layer_flags OBJS LAYER_PREFIX MODULE_PREFIX — per-object flags
# (Kbuild CFLAGS_<path>.o)
nrc_layer_flags = $(foreach o,$(1),$(eval CFLAGS_$(o) := -I$(nrc_dir)/$(dir $(o)) \
	-DNRC_DBG_PREFIX=$(2) -DNRC_DBG_MODULE=$(3)))

ifdef CONFIG_NRC7394_LAYERS_2
obj-$(CONFIG_NRC7394) += nrc_spi.o nrc_wlan.o
obj-$(CONFIG_NRC7394_MCP) += nrc-mcp.o
nrc_spi-y := $(nrc_spi_objs) $(nrc_core_objs) assembly/nrc-assembly.o
nrc_wlan-y := $(nrc_wlan_objs) frontend/nrc_wlan/nrc-wlan-module.o
nrc-mcp-y := $(nrc_mcp_objs) frontend/nrc_mcp/nrc-mcp-module.o
$(call nrc_layer_flags,$(nrc_spi_objs) assembly/nrc-assembly.o,nrc_spi_,nrc_spi_)
$(call nrc_layer_flags,$(nrc_core_objs),nrc_core_,nrc_spi_)
$(call nrc_layer_flags,$(nrc_wlan-y),nrc_wlan_,nrc_wlan_)
$(call nrc_layer_flags,$(nrc-mcp-y),nrc_mcp_,nrc_mcp_)
ifneq ($(CONFIG_NRC7394_WLAN_EXT),)
obj-$(CONFIG_NRC7394_WLAN_EXT) += nrc_wlan_ext.o
nrc_wlan_ext-y := $(nrc_ext_objs) frontend/nrc_wlan/ext/nrc-wlan-ext-module.o
$(call nrc_layer_flags,$(nrc_wlan_ext-y),nrc_wlan_ext_,nrc_wlan_ext_)
endif
endif

# The MCP frontend is always part of the single module (NRC7394_MCP has no
# prompt there): the assembly starts it, and the radio runs without it if it
# fails
ifdef CONFIG_NRC7394_LAYERS_1
obj-$(CONFIG_NRC7394) += nrc.o
nrc-y := $(nrc_spi_objs) $(nrc_core_objs) $(nrc_wlan_objs) $(nrc_ext_objs) \
	 $(nrc_mcp_objs) assembly/nrc-assembly.o
$(call nrc_layer_flags,$(nrc_spi_objs) assembly/nrc-assembly.o,nrc_spi_,nrc_)
$(call nrc_layer_flags,$(nrc_core_objs),nrc_core_,nrc_)
$(call nrc_layer_flags,$(nrc_wlan_objs),nrc_wlan_,nrc_)
$(call nrc_layer_flags,$(nrc_ext_objs),nrc_wlan_ext_,nrc_)
$(call nrc_layer_flags,$(nrc_mcp_objs),nrc_mcp_,nrc_)
endif

CFLAGS_assembly/nrc-assembly.o += \
	-DNRC_ASSEMBLY_LAYERS=$(if $(CONFIG_NRC7394_LAYERS_1),1,2)

# The extension also reads the headers of nrc_wlan, whose extension it is
$(foreach o,$(filter frontend/nrc_wlan/ext/%,$(nrc_wlan_ext-y) $(nrc_ext_objs)),\
	$(eval CFLAGS_$(o) += -I$(nrc_dir)/frontend/nrc_wlan))
