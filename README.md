# OpenWrt 24.10.0 for TP-Link TL-WDR5620 v4

Board support, freestanding MIPS32r2 LE boot stubs, and ImageBuilder scripts for **TP-Link TL-WDR5620 v4** (`hwVer:4.0`: MT7620A, MT7613BE 5 GHz, RTL8367S 5×GbE, 64 MiB RAM).

Tested on hardware with OpenWrt 24.10.0 (Linux 6.6.73): RTL8367S gigabit switch, 2.4 GHz (20 dBm), 5 GHz VHT80 (23 dBm), LuCI, GPIOs/LEDs, and 16 MiB SPI NOR JFFS2 persistence.

## Prerequisites

- **Hardware flash upgrade**: The stock 4 MiB SPI NOR cannot hold OpenWrt 24.10.0. Persistent installation requires a replacement **16 MiB (128 Mbit) SOP-8 SPI NOR chip** (e.g., `W25Q128JV-IQ`, `GD25Q128C`, `MX25L12835F`), an SPI programmer (`flashrom`), and SMD rework capability. See [docs/hardware.md](docs/hardware.md) for compatible JEDEC IDs and flash layout.
- **UART (optional)**: 3.3V USB-UART adapter (`57600 8N1`) for serial console or RAM-boot testing.
- **Build host (Linux x86_64)**: `clang`, `lld`, `llvm`, `gcc`, `make`, `python3`, `dtc`, `fdtput`, `cpio`, `curl`, `tar`, `zstd`, `patch`, `readelf`, kernel `dt-bindings` headers (`kernel-devel` / `linux-headers`), and `qemu-mipsel-static`.

## Build

```bash
./scripts/build.sh
./scripts/verify.sh
```

Environment overrides:
- `OPENWRT_MIRROR`: custom OpenWrt download mirror (default: `https://downloads.openwrt.org`)
- `OPENWRT_IB_DIR`: path to a pre-extracted OpenWrt 24.10.0 `ramips/mt7620` ImageBuilder
- `OPENWRT_PACKAGES`: custom package list passed to ImageBuilder

### Output Artifacts (`out/`)

| File | Target | Notes |
|---|---|---|
| `tphead-chainloader.bin` | `0x028000..0x030000` (`32 KiB`) | `TPHEAD` + LZMA chainloader; stages kernel from `0xBC030000` into cached RAM via 32-bit reads and injects 5 GHz EEPROM from `0xBC01FA00` into DTB |
| `wdr5620-24.10-initramfs-ramboot.bin` | RAM `0x80008000` | Self-relocating initramfs image for TFTP RAM boot |
| `wdr5620-24.10-16m-opt2.bin` | Flash `0x028000+` | `tphead-chainloader.bin` + 64 KiB-aligned kernel `uImage` + SquashFS + `padjffs2` (`~9.2 MiB` free for JFFS2 `rootfs_data`) |

## Installation (16 MiB Flash Upgrade)

1. Read and verify a backup of the stock 4 MiB SPI NOR chip (`0x000000..0x028000` must be preserved — `0x01F000..0x020000` holds the device MAC and 2.4 GHz / 5 GHz RF calibration).
2. Program the replacement 16 MiB chip with your preserved `0x000000..0x028000` region followed by `out/wdr5620-24.10-16m-opt2.bin` starting at offset `0x028000` (pad remaining tail to `0x1000000` with `0xFF`), then read back and verify checksums.
3. Solder the 16 MiB chip and power on. Default management IP is `192.168.1.1` on LAN ports `0–3` (port `4` defaults to WAN).
4. Subsequent upgrades use standard OpenWrt `sysupgrade` against `mtd4` (`firmware`, `0x030000..0x1000000`).

## Repository Layout

```text
bootstub/   Freestanding MIPS32r2 LE RAM loader, chainloader, 5G EEPROM patcher, and unit tests
board/      DTS (4M / 16M) and rootfs overlay (switch setup, 64 MiB sysctl, boot tuning)
docs/       Hardware and flash layout reference
patches/    OpenWrt 24.10.0 board support patch
scripts/    Build and offline verification harness
tools/      Image packer and inspector
```

## License

`GPL-2.0-or-later` — see [LICENSE](LICENSE). Files carrying `GPL-2.0-or-later OR MIT` SPDX headers may also be used under MIT.
