# SPDX-License-Identifier: BSD-3-Clause-Clear
#
# WLAN extension (nrc_wlan_ext.ko): a sub-module of nrc_wlan that holds its
# private generic netlink interface. It is built against nrc_wlan's exports
# and loaded after it.

# This directory, then nrc_wlan's (its interface and its headers)
ccflags-y += -I$(src) -I$(srctree)/$(src)/..

# Unique symbol prefix for this module's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_wlan_ext_

obj-$(CONFIG_NRC7394_WLAN_EXT) += nrc_wlan_ext.o

nrc_wlan_ext-y := nrc-netlink.o \
		  nrc-apf.o \
		  nrc-wlan-ext-init.o \
		  nrc-wlan-ext-module.o
