<!-- SPDX-License-Identifier: BSD-3-Clause-Clear -->

# Newracom NRC7394 802.11ah (HaLow) driver

Modular Linux kernel driver for the Newracom NRC7394 Wi-Fi HaLow
(IEEE 802.11ah / S1G) chipset attached over SPI. It is built from a SPI
backend, a HAL core and frontends, packed into one to three modules (see
Module layout).

This directory contains the driver source only. Firmware, board-data files,
userland tools, test packages and developer documentation are distributed
separately.

## Modules

```
  nrc_spi.ko  ->  nrc_core.ko  ->  nrc_wlan.ko   (mac80211 frontend)
  (backend)       (HAL)              -> nrc_wlan_ext.ko (optional extension)
                                   nrc-mcp.ko    (optional MCP frontend)
```

| Module      | Layer    | Role                                                  |
|-------------|----------|-------------------------------------------------------|
| nrc_spi     | Backend  | C-SPI transport, slot/credit management, GPIO (reset, wakeup, IRQ) |
| nrc_core    | HAL      | Firmware lifecycle, WIM protocol, power-save state machine, board data |
| nrc_wlan    | Frontend | mac80211 driver: STA/AP, S1G, TWT, power save          |
| nrc_wlan_ext| Frontend | Optional extension of nrc_wlan: vendor generic netlink interface, packet filter (APF) |
| nrc-mcp     | Frontend | Optional management/control-plane netlink interface   |

Layers communicate only through the interface and callback structures
declared in `common/`; no layer includes another layer's private headers.

### Module layout

The same layers can be packed into fewer modules (`Module layout` in
Kconfig). The code is the same in every layout.

| Layout | Kconfig                    | Modules |
|--------|----------------------------|---------|
| 3      | `CONFIG_NRC7394_LAYERS_3` (default) | nrc_spi, nrc_core, nrc_wlan, nrc_wlan_ext, nrc-mcp |
| 2      | `CONFIG_NRC7394_LAYERS_2`  | nrc_spi (SPI backend and HAL core), nrc_wlan, nrc_wlan_ext, nrc-mcp |
| 1      | `CONFIG_NRC7394_LAYERS_1`  | nrc (every layer, the MCP frontend, and the WLAN extension with `CONFIG_NRC7394_WLAN_EXT`) |

In layouts 2 and 1 the modules are built in this directory by
`assembly/layers.mk`, and `assembly/nrc-assembly.c` starts the layers they
hold. Module parameters keep their names; with the driver built in, their
prefix is the module name (`nrc_spi.`, `nrc.`).

## Directory layout

```
nrc/
├── Kconfig                 CONFIG_NRC7394 and its CONFIG_NRC7394_* options
├── Makefile                Kbuild entry (recurses into the layers below)
├── assembly/               Layouts 2 and 1: layers.mk and the module registration
├── common/                 Shared headers and cross-layer interfaces
├── backend/
│   ├── dts/                Example device-tree overlay
│   └── nrc_spi/            SPI backend module
├── hal/
│   └── nrc_core/           HAL core module
└── frontend/
    ├── nrc_wlan/           mac80211 frontend module
    │   └── ext/            WLAN extension module (optional)
    └── nrc_mcp/            MCP frontend module (optional)
```

## Kernel configuration

```
Device Drivers -> Network device support -> Wireless LAN
  -> Newracom NRC7394 802.11ah HaLow driver (modular)   [CONFIG_NRC7394=m]
     -> Module layout                                    [CONFIG_NRC7394_LAYERS_3/2/1]
     -> NRC7394 MCP frontend (nrc-mcp.ko)                [CONFIG_NRC7394_MCP]
     -> NRC7394 WLAN extension (nrc_wlan_ext.ko)         [CONFIG_NRC7394_WLAN_EXT]
     -> Enable debug support                             [CONFIG_NRC7394_DEBUG]
     -> IBSS (ad-hoc) mode                               [CONFIG_NRC7394_IBSS]
     -> TX power set by iw/iwconfig                      [CONFIG_NRC7394_IW_TXPOWER]
```

Dependencies: `CONFIG_MAC80211`, `CONFIG_SPI`, `CONFIG_FW_LOADER`.

## Building

The driver is built by the kernel build system (Kbuild) like any other
in-tree driver; there is no separate out-of-tree build.

```sh
make menuconfig                                  # enable CONFIG_NRC7394=m
make -j$(nproc) modules
```

To rebuild only this directory in a configured tree:

```sh
make -j$(nproc) M=drivers/net/wireless/newracom/nrc modules
```

If the tree's configuration does not select the driver, the options can be
given on the command line instead:

```sh
make -j$(nproc) M=drivers/net/wireless/newracom/nrc \
     CONFIG_NRC7394=m CONFIG_NRC7394_MCP=m CONFIG_NRC7394_WLAN_EXT=m modules
```

`CONFIG_NRC7394_DEBUG=y` enables the driver's debug output and the
debug-only interfaces; the kernel's own debug-info options control symbols.

## Firmware and board data

The driver loads its firmware and board-data files through the kernel
firmware loader (`request_firmware()`), so they must be present under
`/lib/firmware`. The file names are given by the `fw_name` and `bd_name`
module parameters of the frontend module (`nrc_wlan` or `nrc-mcp`). The firmware files themselves are
not part of this tree.

## Loading

The modules are loaded in dependency order. With the modules installed,
`modprobe` resolves the chain automatically:

```sh
modprobe nrc_wlan          # loads nrc_spi -> nrc_core -> nrc_wlan
modprobe nrc_wlan_ext      # optional WLAN extension
modprobe nrc-mcp           # optional MCP frontend
```

These are the layout 3 names; in layout 2 `nrc_spi` holds the HAL core
(there is no `nrc_core`), and layout 1 is `modprobe nrc` alone.

Module parameters can be set on the command line or in `/etc/modprobe.d/`.
Use `modinfo nrc_spi`, `modinfo nrc_core` and `modinfo nrc_wlan` to list the
available parameters.

Unload in reverse order:

```sh
modprobe -r nrc_wlan_ext   # if loaded
modprobe -r nrc_wlan       # or nrc-mcp
modprobe -r nrc_core
modprobe -r nrc_spi
```

## Debugging

Runtime debug controls are exposed through debugfs: the SPI, HAL core and
MCP layers under `/sys/kernel/debug/nrc/<spi device>/`, the mac80211
frontend under its wiphy directory `/sys/kernel/debug/ieee80211/phyN/`
(for example `debug_mask` and `skb_stats`).
Kernel log output can be followed with `dmesg -wH`.

## License

See the SPDX identifiers and license headers in the individual source files.
