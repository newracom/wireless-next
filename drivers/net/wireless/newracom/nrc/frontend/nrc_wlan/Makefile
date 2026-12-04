# SPDX-License-Identifier: BSD-3-Clause-Clear
# NRC WLAN Frontend Module Makefile
nrc_layer_dir := $(dir $(lastword $(MAKEFILE_LIST)))
# Standalone external build (cd <layer> && make): the extension point is on
# as in the top Makefile (WLAN_EXT, default y); in-tree builds use Kconfig
ifneq ($(KBUILD_EXTMOD),)
ifndef COMMON_CFLAGS
WLAN_EXT ?= y
endif
endif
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

M_SRC = nrc_wlan

# Support both module (obj-m) and built-in (obj-y) compilation
ifneq ($(CONFIG_NRC7394),)
obj-$(CONFIG_NRC7394) += $(M_SRC).o
else
obj-m += $(M_SRC).o
endif

nrc_wlan-objs = $(NRC_WLAN_OBJS) nrc-wlan-module.o

# The extension, a sub-module loaded after this one (in-tree build; the top
# Makefile builds it after this module)
obj-$(CONFIG_NRC7394_WLAN_EXT) += ext/

# Base compilation flags
ccflags-y := -I$(src)

# Unique symbol prefix for this layer's debug state (see common/nrc-debug-common.h)
ccflags-y += -DNRC_DBG_PREFIX=nrc_wlan_

# Add common include path (fallback to relative path if not provided)
ifdef COMMON_INCLUDE
    ccflags-y += -I$(COMMON_INCLUDE)
else ifeq ($(KBUILD_EXTMOD),)
    # In-tree build (distro/PPA kernel package, often out-of-source O=).
    # Kbuild resolves a relative -I$(src) differently across versions: newer
    # Kbuild auto-anchors $(src) to $(srctree); older Kbuild (e.g. 5.x) does
    # not, so out-of-source builds fail to find common/. Provide both the plain
    # and $(srctree)-anchored paths -- a non-existent -I dir is harmless -- so
    # the headers resolve on any kernel version.
    ccflags-y += -I$(src)/../../common -I$(srctree)/$(src)/../../common
else
    # Standalone external module build (cd <layer> && make): $(src) is absolute.
    ccflags-y += -I$(src)/../../common
endif

# Add common flags passed from main Makefile or set defaults for built-in
ifdef COMMON_CFLAGS
    ccflags-y += $(COMMON_CFLAGS)
else
    # Default flags for built-in compilation
    ccflags-y += -Wall -Werror
    ifneq ($(KBUILD_EXTMOD),)
        # Standalone external build (cd <layer> && make): the feature options
        # of the top Makefile with the same defaults, so every layer agrees
        # (struct nrc_vif depends on IW_TXPOWER). In-tree builds use Kconfig.
        IBSS ?= n
        IW_TXPOWER ?= y
        ifeq ($(IBSS),y)
            ccflags-y += -DCONFIG_NRC7394_IBSS=1
        endif
        ifeq ($(IW_TXPOWER),y)
            ccflags-y += -DCONFIG_NRC7394_IW_TXPOWER=1
        endif
        ifeq ($(WLAN_EXT),y)
            ccflags-y += -DCONFIG_NRC7394_WLAN_EXT=1
        endif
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
include $(nrc_layer_dir)../../kbuild-branch-protection.mk

all: modules

modules:
	@$(MAKE) -C $(KDIR) M=$$PWD modules

modules_install:
	@$(MAKE) -C $(KDIR) M=$$PWD modules_install

install: modules
	@sudo insmod $(M_SRC).ko

test: modules
	@sudo insmod $(M_SRC).ko
	@sudo rmmod -f $(M_SRC)

clean:
	@$(MAKE) -C $(KDIR) M=$$PWD clean

checkstyle:
	@$(CHECKPATCH) --root=$(KDIR) -file -terse --ignore=LINUX_VERSION_CODE -no-tree *.c *.h
