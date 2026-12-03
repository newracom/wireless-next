# SPDX-License-Identifier: BSD-3-Clause-Clear
# Objects of the SPI backend layer, shared by this layer's Makefile and the
# layer assembly (assembly/layers.mk). The module registration file is not here.
NRC_SPI_OBJS := \
	nrc-hif-cspi.o \
	nrc-spi-hif-ops.o \
	nrc-spi-gpio.o \
	nrc-debug.o \
	nrc-spi-callback.o \
	nrc-spi-device.o \
	nrc-spi-params.o \
	nrc-spi-init.o
