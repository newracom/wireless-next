# SPDX-License-Identifier: BSD-3-Clause-Clear
# Objects of the WLAN extension (nrc_wlan_ext), shared by this module's
# Makefile and the layer assembly (assembly/layers.mk). The module registration
# file is not here.
NRC_WLAN_EXT_OBJS := \
	nrc-netlink.o \
	nrc-apf.o \
	nrc-wlan-ext-init.o
