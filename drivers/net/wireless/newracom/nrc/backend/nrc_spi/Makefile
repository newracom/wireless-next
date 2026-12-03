# SPDX-License-Identifier: BSD-3-Clause-Clear

# Unique symbol prefix for this layer's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_spi_

obj-$(CONFIG_NRC7394) += nrc_spi.o

# Objects of this layer (objs.mk, shared with assembly/layers.mk)
nrc_layer_dir := $(dir $(lastword $(MAKEFILE_LIST)))
include $(nrc_layer_dir)objs.mk
nrc_spi-y := $(NRC_SPI_OBJS) nrc-spi-module.o
