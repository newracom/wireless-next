# SPDX-License-Identifier: BSD-3-Clause-Clear

# Unique symbol prefix for this layer's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_wlan_

obj-$(CONFIG_NRC7394) += nrc_wlan.o

# Objects of this layer, with the interface of the WLAN extension when it
# is built (objs.mk, shared with assembly/layers.mk)
nrc_layer_dir := $(dir $(lastword $(MAKEFILE_LIST)))
include $(nrc_layer_dir)objs.mk
nrc_wlan-y := $(NRC_WLAN_OBJS) nrc-wlan-module.o

obj-$(CONFIG_NRC7394_WLAN_EXT) += ext/
