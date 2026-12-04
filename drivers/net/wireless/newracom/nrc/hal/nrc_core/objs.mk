# SPDX-License-Identifier: BSD-3-Clause-Clear
# Objects of the HAL core layer, shared by this layer's Makefile and the
# layer assembly (assembly/layers.mk). The module registration file is not here.
NRC_CORE_OBJS := \
	hif.o \
	wim.o \
	nrc-init.o \
	nrc-bd.o \
	nrc-debug.o \
	nrc-hal-callback.o \
	nrc-hal-ops-impl.o \
	nrc-hal-export.o \
	nrc-fw.o \
	nrc-hal-init.o \
	nrc-tx.o \
	nrc-ps.o \
	nrc-trx-stats.o \
	nrc-recovery.o
