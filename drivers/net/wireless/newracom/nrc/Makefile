# SPDX-License-Identifier: BSD-3-Clause-Clear
#
# Newracom NRC7394 Modular Driver Build System
#

KDIR ?= /lib/modules/$(shell uname -r)/build

# Debug mode (default: n)
DEBUG ?= n

# IBSS (ad-hoc) mode, Kconfig NRC7394_IBSS (default: n)
IBSS ?= n

# TX power set by iw/iwconfig, Kconfig NRC7394_IW_TXPOWER (default: y)
IW_TXPOWER ?= y

# WLAN extension nrc_wlan_ext.ko (private netlink interface), Kconfig
# NRC7394_WLAN_EXT (default: y)
WLAN_EXT ?= y

# Module layout (assembly/layers.mk): 3 = nrc_spi, nrc_core, nrc_wlan, nrc-mcp;
# 2 = nrc_spi (SPI backend + HAL core), nrc_wlan, nrc-mcp; 1 = nrc (every layer).
# The WLAN extension nrc_wlan_ext comes with WLAN_EXT=y as its own module in 3
# and 2, inside nrc in 1.
LAYERS ?= 3

# Auto-detect architecture for native builds
ifeq ($(ARCH),)
    UNAME_ARCH := $(shell uname -m)
    ifeq ($(UNAME_ARCH),x86_64)
        ARCH := x86_64
    else ifeq ($(UNAME_ARCH),aarch64)
        ARCH := arm64
    else ifeq ($(UNAME_ARCH),armv7l)
        ARCH := arm
    else
        ARCH := $(UNAME_ARCH)
    endif
endif

# Module directories
BACKEND_DIR = backend/nrc_spi
HAL_DIR = hal/nrc_core
WLAN_DIR = frontend/nrc_wlan
MCP_DIR = frontend/nrc_mcp
WLAN_EXT_DIR = $(WLAN_DIR)/ext
COMMON_DIR = common

# Common paths. CURDIR, not PWD: PWD is inherited from the invoking
# shell, so `make -C <this dir>` (as an installer or CI does) would
# point the include and the Module.symvers paths at the caller's
# directory instead of this one.
COMMON_INCLUDE = $(CURDIR)/$(COMMON_DIR)

# Collected build outputs (all .ko files in one place)
ARTIFACTS_DIR ?= $(CURDIR)/artifacts
ifeq ($(LAYERS),3)
KO_FILES = $(BACKEND_DIR)/nrc_spi.ko $(HAL_DIR)/nrc_core.ko \
           $(WLAN_DIR)/nrc_wlan.ko $(MCP_DIR)/nrc-mcp.ko
ifeq ($(WLAN_EXT),y)
KO_FILES += $(WLAN_EXT_DIR)/nrc_wlan_ext.ko
endif
else ifeq ($(LAYERS),2)
KO_FILES = nrc_spi.ko nrc_wlan.ko nrc-mcp.ko
ifeq ($(WLAN_EXT),y)
KO_FILES += nrc_wlan_ext.ko
endif
else ifeq ($(LAYERS),1)
KO_FILES = nrc.ko
else
$(error LAYERS=$(LAYERS): use 3, 2 or 1)
endif

# Module install path (for modprobe support)
INSTALL_MOD_DIR ?= /lib/modules/$(shell uname -r)/extra/nrc
# Every module any layout builds: an install removes the other layouts' ones
ALL_KO_NAMES = nrc_spi.ko nrc_core.ko nrc_wlan.ko nrc_wlan_ext.ko nrc-mcp.ko nrc.ko

# Firmware
FIRMWARE_DIR    = firmware
FW_SRC          = $(FIRMWARE_DIR)/nrc7394_cspi.bin
FW_DST_NAME     = uni_s1g.bin
BD_SRC          = $(FIRMWARE_DIR)/nrc7394_bd.dat
LIB_FIRMWARE    = /lib/firmware

# Compilation flags
COMMON_CFLAGS := -Wall -Werror

# Debug mode flags
ifeq ($(DEBUG),y)
    COMMON_CFLAGS += -DCONFIG_NRC7394_DEBUG=1 -g
endif

ifeq ($(IBSS),y)
    COMMON_CFLAGS += -DCONFIG_NRC7394_IBSS=1
endif

ifeq ($(IW_TXPOWER),y)
    COMMON_CFLAGS += -DCONFIG_NRC7394_IW_TXPOWER=1
endif

ifeq ($(WLAN_EXT),y)
    COMMON_CFLAGS += -DCONFIG_NRC7394_WLAN_EXT=1
endif

.PHONY: all modules clean install uninstall firmware_install help
.PHONY: backend hal wlan wlan_ext mcp collect ko-list

all: modules

# Build all modules in dependency order (sequential)
# One make run: each module is built once (hal/wlan/mcp depend on backend/hal);
# separate sub-makes rebuilt backend 4 times and hal 3 times
ifeq ($(LAYERS),3)
modules: backend hal wlan $(if $(filter y,$(WLAN_EXT)),wlan_ext) mcp
	@echo "All modules built successfully!"
else
modules:
	@echo "Building $(KO_FILES) (LAYERS=$(LAYERS))..."
	@$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		NRC_LAYERS=$(LAYERS) WLAN_EXT=$(WLAN_EXT) COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) modules
	@$(MAKE) --no-print-directory collect
	@echo "All modules built successfully!"
endif

backend:
	@echo "Building nrc_spi.ko..."
	@$(MAKE) -C $(BACKEND_DIR) \
		KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		COMMON_INCLUDE=$(COMMON_INCLUDE) \
		COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) modules
	@$(MAKE) --no-print-directory collect

hal: backend
	@echo "Building nrc_core.ko..."
	@$(MAKE) -C $(HAL_DIR) \
		KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		COMMON_INCLUDE=$(COMMON_INCLUDE) \
		COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) \
		KBUILD_EXTRA_SYMBOLS=$(CURDIR)/$(BACKEND_DIR)/Module.symvers modules
	@$(MAKE) --no-print-directory collect

wlan: hal
	@echo "Building nrc_wlan.ko..."
	@$(MAKE) -C $(WLAN_DIR) \
		KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		COMMON_INCLUDE=$(COMMON_INCLUDE) WLAN_EXT=$(WLAN_EXT) \
		COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) \
		KBUILD_EXTRA_SYMBOLS="$(CURDIR)/$(BACKEND_DIR)/Module.symvers $(CURDIR)/$(HAL_DIR)/Module.symvers" modules
	@$(MAKE) --no-print-directory collect

# The extension of nrc_wlan, built against nrc_wlan's exports
wlan_ext: wlan
	@echo "Building nrc_wlan_ext.ko..."
	@$(MAKE) -C $(WLAN_EXT_DIR) \
		KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		COMMON_INCLUDE=$(COMMON_INCLUDE) \
		COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) \
		KBUILD_EXTRA_SYMBOLS="$(CURDIR)/$(BACKEND_DIR)/Module.symvers $(CURDIR)/$(HAL_DIR)/Module.symvers $(CURDIR)/$(WLAN_DIR)/Module.symvers" modules
	@$(MAKE) --no-print-directory collect

mcp: hal
	@echo "Building nrc-mcp.ko..."
	@$(MAKE) -C $(MCP_DIR) \
		KDIR=$(KDIR) ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		COMMON_INCLUDE=$(COMMON_INCLUDE) \
		COMMON_CFLAGS="$(COMMON_CFLAGS)" \
		KBUILD_MODPOST_WARN=$(KBUILD_MODPOST_WARN) \
		KBUILD_EXTRA_SYMBOLS="$(CURDIR)/$(BACKEND_DIR)/Module.symvers $(CURDIR)/$(HAL_DIR)/Module.symvers" modules
	@$(MAKE) --no-print-directory collect

# Copy every built .ko into ARTIFACTS_DIR so they are all in one place
collect:
	@mkdir -p $(ARTIFACTS_DIR)
	@for ko in $(ARTIFACTS_DIR)/*.ko; do \
		case " $(notdir $(KO_FILES)) " in *" $$(basename $$ko) "*) ;; *) rm -f "$$ko";; esac; \
	done
	@copied=""; \
	for ko in $(KO_FILES); do \
		if [ -f "$$ko" ]; then \
			cp -p "$$ko" $(ARTIFACTS_DIR)/; \
			copied="$$copied $$(basename $$ko)"; \
		fi; \
	done; \
	echo "Artifacts ($(ARTIFACTS_DIR)):$$copied"

clean:
	@$(MAKE) -C $(BACKEND_DIR) clean
	@$(MAKE) -C $(HAL_DIR) clean
	@$(MAKE) -C $(WLAN_DIR) clean
	@$(MAKE) -C $(WLAN_EXT_DIR) clean
	@$(MAKE) -C $(MCP_DIR) clean
	@$(MAKE) -C $(KDIR) M=$(CURDIR) NRC_LAYERS=1 clean
	@rm -rf $(ARTIFACTS_DIR)
	@echo "Clean completed!"

# Aliases for Docker build script compatibility
clean-all: clean
clean-backend:
	@$(MAKE) -C $(BACKEND_DIR) clean
clean-hal:
	@$(MAKE) -C $(HAL_DIR) clean
clean-frontend clean-wlan:
	@$(MAKE) -C $(WLAN_DIR) clean
	@$(MAKE) -C $(WLAN_EXT_DIR) clean
clean-mcp:
	@$(MAKE) -C $(MCP_DIR) clean

firmware_install:
	@echo "Installing firmware to $(LIB_FIRMWARE)..."
	@if [ ! -f "$(FW_SRC)" ]; then \
		echo "Error: $(FW_SRC) not found"; exit 1; \
	fi
	@if [ ! -f "$(BD_SRC)" ]; then \
		echo "Error: $(BD_SRC) not found"; exit 1; \
	fi
	@sudo install -m 0644 $(FW_SRC) $(LIB_FIRMWARE)/$(FW_DST_NAME)
	@sudo install -m 0644 $(BD_SRC) $(LIB_FIRMWARE)/
	@echo "  $(FW_SRC) -> $(LIB_FIRMWARE)/$(FW_DST_NAME)"
	@echo "  $(BD_SRC) -> $(LIB_FIRMWARE)/$(notdir $(BD_SRC))"
	@echo "Firmware installed!"

install: modules firmware_install modules_install
	@echo "Running depmod..."
	@sudo depmod -a
	@echo "Install completed! Use 'modprobe nrc_spi / nrc_core / nrc_wlan / nrc_wlan_ext / nrc-mcp' to load."

uninstall:
	@echo "Removing installed modules..."
	@sudo rm -f $(addprefix $(INSTALL_MOD_DIR)/,$(ALL_KO_NAMES))
	@echo "Removing installed firmware..."
	@sudo rm -f $(LIB_FIRMWARE)/$(FW_DST_NAME)
	@sudo rm -f $(LIB_FIRMWARE)/$(notdir $(BD_SRC))
	@echo "Running depmod..."
	@sudo depmod -a
	@echo "Uninstall completed!"

modules_install:
	@echo "Installing kernel modules to $(INSTALL_MOD_DIR)..."
	@sudo install -d $(INSTALL_MOD_DIR)
	@sudo rm -f $(addprefix $(INSTALL_MOD_DIR)/,$(filter-out $(notdir $(KO_FILES)),$(ALL_KO_NAMES)))
	@for ko in $(KO_FILES); do \
		if [ -f "$$ko" ]; then \
			sudo install -m 0644 $$ko $(INSTALL_MOD_DIR)/; \
			echo "  $$ko -> $(INSTALL_MOD_DIR)/"; \
		fi; \
	done
	@echo "Kernel modules installed!"

# The .ko files of this LAYERS build (paths in the tree), for build scripts
ko-list:
	@echo $(KO_FILES)

help:
	@echo "NRC7394 Modular Driver Build System"
	@echo ""
	@echo "Targets:"
	@echo "  all/modules  - Build all modules"
	@echo "  backend      - Build nrc_spi.ko only"
	@echo "  hal          - Build nrc_core.ko only"
	@echo "  wlan         - Build nrc_wlan.ko only"
	@echo "  wlan_ext     - Build nrc_wlan.ko and its extension nrc_wlan_ext.ko"
	@echo "  mcp          - Build nrc-mcp.ko only"
	@echo "  clean        - Clean all modules"
	@echo "  install          - Build + install modules & firmware to system (requires sudo)"
	@echo "  firmware_install - Install firmware files to $(LIB_FIRMWARE) only"
	@echo "  modules_install  - Install .ko files to $(INSTALL_MOD_DIR) + firmware"
	@echo "  uninstall        - Remove installed modules & firmware from system"
	@echo ""
	@echo "Options:"
	@echo "  DEBUG=y      - Enable debug messages and symbols"
	@echo "  IBSS=y       - Enable IBSS (ad-hoc) mode (firmware needs IBSS too)"
	@echo "  IW_TXPOWER=n - Ignore iw/iwconfig TX power (board data only)"
	@echo "  WLAN_EXT=n   - No nrc_wlan_ext.ko (private netlink interface)"
	@echo "  LAYERS=2     - nrc_spi.ko (SPI backend + HAL core), nrc_wlan.ko, nrc_wlan_ext.ko, nrc-mcp.ko"
	@echo "  LAYERS=1     - nrc.ko (every layer)"
	@echo ""
	@echo "Cross-compilation:"
	@echo "  make KDIR=/path/to/kernel ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-"
	@echo ""
	@echo "Examples:"
	@echo "  make                    - Build release version"
	@echo "  make DEBUG=y            - Build debug version"
	@echo "  make clean && make      - Clean rebuild"
