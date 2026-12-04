# SPDX-License-Identifier: BSD-3-Clause-Clear
# NRC WLAN extension (nrc_wlan_ext) Makefile: a sub-module of nrc_wlan, built
# against nrc_wlan's exports and loaded after it
nrc_layer_dir := $(dir $(lastword $(MAKEFILE_LIST)))
include $(nrc_layer_dir)objs.mk
KDIR ?= /lib/modules/$(shell uname -r)/build
CHECKPATCH ?= $(KDIR)/scripts/checkpatch.pl

# Only pass ARCH and CROSS_COMPILE if they are set (for cross-compilation)
ifdef ARCH
    export ARCH
endif
ifdef CROSS_COMPILE
    export CROSS_COMPILE
endif

# Include kernel config only for out-of-tree builds
ifneq ($(KERNELRELEASE),)
    # In-tree build: CONFIG_* already defined
else
    -include $(KDIR)/.config
endif

M_SRC = nrc_wlan_ext

# Support both module (obj-m) and built-in (obj-y) compilation
ifneq ($(CONFIG_NRC7394_WLAN_EXT),)
obj-$(CONFIG_NRC7394_WLAN_EXT) += $(M_SRC).o
else
obj-m += $(M_SRC).o
endif

nrc_wlan_ext-objs = $(NRC_WLAN_EXT_OBJS) nrc-wlan-ext-module.o

# This directory, then nrc_wlan's (its interface and its headers)
ccflags-y := -I$(src) -I$(src)/..

# Unique symbol prefix for this module's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_wlan_ext_

# Add common include path (fallback to relative path if not provided)
ifdef COMMON_INCLUDE
    ccflags-y += -I$(COMMON_INCLUDE)
else ifeq ($(KBUILD_EXTMOD),)
    # In-tree build: see frontend/nrc_wlan/Makefile
    ccflags-y += -I$(src)/../../../common -I$(srctree)/$(src)/../../../common
    ccflags-y += -I$(srctree)/$(src)/..
else
    # Standalone external module build (cd <dir> && make): $(src) is absolute.
    ccflags-y += -I$(src)/../../../common
endif

# Add common flags passed from main Makefile or set defaults for built-in
ifdef COMMON_CFLAGS
    ccflags-y += $(COMMON_CFLAGS)
else
    # Default flags for built-in compilation
    ccflags-y += -Wall -Werror
    ifneq ($(KBUILD_EXTMOD),)
        # Standalone external build: the feature options of the top Makefile
        # with the same defaults, so the headers agree with nrc_wlan's
        IBSS ?= n
        IW_TXPOWER ?= y
        ifeq ($(IBSS),y)
            ccflags-y += -DCONFIG_NRC7394_IBSS=1
        endif
        ifeq ($(IW_TXPOWER),y)
            ccflags-y += -DCONFIG_NRC7394_IW_TXPOWER=1
        endif
        # This module is the extension: its entry points are declared
        ccflags-y += -DCONFIG_NRC7394_WLAN_EXT=1
    endif
endif

# Debug support from Kconfig or make variable
ifdef CONFIG_NRC7394_DEBUG
    ccflags-y += -g
endif
ifeq ($(DEBUG),y)
    # make DEBUG=y selects the same code as Kconfig NRC7394_DEBUG
    ccflags-y += -DCONFIG_NRC7394_DEBUG=1 -g
endif

# Branch protection for kernels built with GCC 8 (see the file)
include $(nrc_layer_dir)../../../kbuild-branch-protection.mk

all: modules

modules:
	@$(MAKE) -C $(KDIR) M=$$PWD modules

modules_install:
	@$(MAKE) -C $(KDIR) M=$$PWD modules_install

clean:
	@$(MAKE) -C $(KDIR) M=$$PWD clean

checkstyle:
	@$(CHECKPATCH) --root=$(KDIR) -file -terse --ignore=LINUX_VERSION_CODE -no-tree *.c *.h
