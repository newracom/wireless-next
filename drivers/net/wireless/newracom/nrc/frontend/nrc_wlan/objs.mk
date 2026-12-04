# SPDX-License-Identifier: BSD-3-Clause-Clear
# Objects of the WLAN frontend layer, shared by this layer's Makefile and the
# layer assembly (assembly/layers.mk). The module registration file is not here.
NRC_WLAN_OBJS := \
	nrc-mac80211.o \
	nrc-mac80211-twt.o \
	nrc-twt-sched.o \
	nrc-trx.o \
	mac80211-ext.o \
	nrc-s1g.o \
	nrc-stats.o \
	nrc-pm.o \
	nrc-ps.o \
	nrc-debug.o \
	nrc-wlan-callback.o \
	nrc-wlan-post-init.o \
	nrc-wlan-params.o \
	nrc-wlan-hal-init.o \
	nrc-wlan-init.o \
	nrc-wim-wlan.o

# Extension point for the nrc_wlan_ext module (Kconfig NRC7394_WLAN_EXT,
# make WLAN_EXT=y)
ifneq ($(filter y m,$(CONFIG_NRC7394_WLAN_EXT) $(WLAN_EXT)),)
NRC_WLAN_OBJS += nrc-wlan-ext.o
endif
