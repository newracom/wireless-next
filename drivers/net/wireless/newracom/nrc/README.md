<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# nrc_modular

Three-layer modular architecture for Newracom NRC WiFi chipsets with SPI interface.

---

## Knowledge Base (Documentation Vault)

This project uses a structured documentation vault. All technical specifications and state machine definitions are interconnected.

Entry Point: [[docs/000_Index|Documentation Index]]

(Use Obsidian, VS Code, or any Markdown previewer to navigate the technical base)

### Modular Design Concepts

* Strict Layer Separation: Frontend (Protocols), HAL (Control/Routing), and Backend (Physical Bus) are completely decoupled.
* Operational Capability Levels: Driver lifecycle is managed by operational levels (DRV_STATE) from INIT(0) to PS(5), ensuring safe state transitions.

---

## Quick Start

### 1. Build

```bash
# Build all modules
make
```

### 2. Manual Installation (Detailed Parameters)

Load the modules in sequence with these practical parameters. This matches the behavior of the automated scripts:

```bash
# 1. Backend: SPI Interface Configuration
sudo insmod nrc_spi.ko \
    hifspeed=20000000 \
    spi_bus_num=0 \
    spi_cs_num=0 \
    spi_gpio_irq=5 \
    spi_polling_interval=0

# 2. HAL: Core layer
sudo insmod nrc_core.ko

# 3. Frontend: WLAN (WiFi) Configuration
sudo insmod nrc_wlan.ko \
    fw_name=uni_s1g.bin \
    bd_name=nrc7394_bd.dat \
    nrc_country_code=US \
    power_save=0 \
    idle_mode=0 \
    set_cca_threshold=-75 \
    ampdu_mode=2 \
    sw_enc=0 \
    debug_level=2

# 4. Optional: its extension, the netlink interface of cli_app and the Web UI
sudo insmod nrc_wlan_ext.ko
```

### 3. Automated Startup (via nrc_pkg)

On a board where the package is installed, the stack's start script loads this driver with its firmware, configuration and network interfaces (the managed install runs it from `halow.target`; `install.sh --no-services` leaves it to you). The modular driver is its default (`stack=modular`).

**Station (STA) Mode:**

```bash
# Usage: sudo ./start.py [sta_type] [security] [country]
# Type 0 = STA, Security 0 = Open
cd /usr/lib/halow/core && sudo ./start.py 0 0 US
```

**Access Point (AP) Mode:**

```bash
# Type 1 = AP, Security 0 = Open
cd /usr/lib/halow/core && sudo ./start.py 1 0 US
```

---

## Architecture Overview

```text
+-------------------------------------+
|     Frontend Layer (Choose One)     |
|  +--------------+---------------+   |
|  | nrc_wlan.ko  |  nrc_mcp.ko   |   |
|  | MAC80211 WiFi|  Management   |   |
|  |  (Standard)  |  (Optional)   |   |
|  +------+-------+---------------+   |
|  | nrc_wlan_ext.ko (optional):  |   |
|  | its netlink interface        |   |
|  +------------------------------+   |
+-----------------+-------------------+
                  |
                  v
+-------------------------------------+
|         HAL Layer (Required)        |
|          nrc_core.ko                |
|   Hardware Abstraction & Core       |
+-----------------+-------------------+
                  |
                  v
+-------------------------------------+
|       Backend Layer (Required)      |
|          nrc_spi.ko                 |
|      SPI Hardware Interface         |
+-------------------------------------+
```

---

## Directory Structure

```text
nrc_modular/
|-- README.md                   # This file
|-- Kconfig                     # Kernel configuration options
|-- Makefile                    # Main build system
|
|-- docs/                       # Documentation Vault
|   |-- 000_Index.md            # Vault Entry Point (Index)
|   |-- dev-overview-architecture.md
|   |-- dev-fw-lifecycle.md
|   `-- ...
|
|-- common/                     # Shared headers (Constants, Types)
|-- backend/                    # Backend Layer (SPI)
|-- hal/                        # HAL Layer (Core)
|-- frontend/                   # Frontend Layer (WLAN/MCP)
`-- scripts/                    # Utility scripts (Debug, Deploy, Test) - repository only
```

---

## Documentation

### User Documentation

| Document | Description |
|----------|-------------|
| [[docs/user-debug|user-debug.md]] | Debug interface usage, debug.sh script, debugfs (repository only - not in a package) |
| [[docs/user-kernel-integration|user-kernel-integration.md]] | Integrating driver into kernel tree, Kconfig |

### Developer Documentation

| Document | Description |
|----------|-------------|
| [[docs/dev-overview-architecture|dev-overview-architecture.md]] | System architecture, module structure, data paths |
| [[docs/dev-layer-wlan|dev-layer-wlan.md]] | WLAN frontend - IEEE 802.11, TX/RX, credit management |
| [[docs/dev-layer-mcp|dev-layer-mcp.md]] | MCP frontend - Custom protocol, netlink channels |
| [[docs/dev-layer-hal|dev-layer-hal.md]] | HAL core - HIF protocol, packet routing, WIM |
| [[docs/dev-layer-spi|dev-layer-spi.md]] | SPI backend - Physical interface, slot management |
| [[docs/dev-power-management|dev-power-management.md]] | Power management - States, sleep/wake flows |
| [[docs/dev-fw-lifecycle|dev-fw-lifecycle.md]] | Firmware lifecycle - Load, start, restart flows |

---

## Building

### Native Build

```bash
# Auto-detect architecture
make

# Cross-compile for ARM64
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
```

---

## Installation

### Automated Deployment

From the repository (`scripts/` is not in a package; a package's `install.sh`
builds and installs the modules itself):

```bash
# Deploy to target device via SSH
./scripts/build-tools/deploy-modules.sh <user>@<board-ip>
```

### Manual Installation (Load Order)

```bash
sudo insmod nrc_spi.ko          # 1. Backend
sudo insmod nrc_core.ko         # 2. HAL
sudo insmod nrc_wlan.ko         # 3. WLAN Frontend
sudo insmod nrc_wlan_ext.ko     # 4. Optional: its extension (cli_app, Web UI)
```

---

## Debugging

### Debug Interface

```bash
# Use the integrated debug tool (repository only: scripts/ is not in a package)
sudo ./scripts/debug/debug.sh status
sudo ./scripts/debug/debug.sh mask preset verbose

# Monitor kernel log
dmesg -wH
```

See [[docs/user-debug|User Debug Guide]] for comprehensive instructions (repository only - not in a package).

---

## Supported Platforms

* Raspberry Pi 4 (ARM64)
* Linux kernel 5.10+ (Tested on 5.10.17, 6.12.47)
* Requirements: CONFIG_CFG80211=m, CONFIG_MAC80211=m, CONFIG_SPI=y

---

Copyright (c) 2016-2024 Newracom, Inc.
