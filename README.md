# OpenWrt for TP-Link TL-WDR5620 v4

Board support, freestanding MIPS32r2 LE boot stubs, reproducible ImageBuilder scripts, and GitHub Actions CI for **TP-Link TL-WDR5620 v4** (`hwVer:4.0`: MT7620A, MT7613BE 5 GHz, RTL8367S 5×GbE, 64 MiB RAM).

- **Tracked release:** OpenWrt **`25.12`** (currently `25.12.7`, Linux `6.12`, `apk` package manager), pinned in [`versions.sh`](versions.sh).
- **Automated security updates:** `.github/workflows/sync-upstream.yml` checks daily for new OpenWrt `25.12.x` point releases and opens a PR bumping `versions.sh`; merging triggers `.github/workflows/build.yml` to build, verify, and publish GitHub Releases with `SHA256SUMS` and `manifest.json`.
- **Hardware verification:** Hardware bringup (RTL8367S switch, 2.4 GHz 20 dBm, 5 GHz VHT80 23 dBm, LuCI, GPIOs/LEDs, 16 MiB SPI NOR JFFS2 persistence) was verified on OpenWrt 24.10.0 (Linux 6.6.73). The port now targets `25.12.x` (Linux 6.12 / `apk`); test new major upgrades via `ramboot` before flashing if desired.

## Prerequisites

- **Hardware flash upgrade:** The stock 4 MiB SPI NOR cannot hold modern OpenWrt. Persistent installation requires a replacement **16 MiB (128 Mbit) SOP-8 SPI NOR chip** (e.g., `W25Q128JV-IQ`, `GD25Q128C`, `MX25L12835F`), an SPI programmer (`flashrom`), and SMD rework capability. See [docs/hardware.md](docs/hardware.md) for compatible JEDEC IDs and flash layout.
- **UART (optional):** 3.3V USB-UART adapter (`57600 8N1`) for serial console or RAM-boot testing.
- **Build host (Linux x86_64):** `clang`, `lld`, `llvm`, `gcc`, `make`, `python3`, `dtc`, `fdtput`, `cpio`, `curl`, `wget`, `tar`, `zstd`, `patch`, `readelf`, kernel `dt-bindings` headers (`kernel-devel` / `linux-headers`), and `qemu-mipsel-static`.

## Build

```bash
./scripts/sync_upstream.sh --check   # Check for newer OpenWrt release in tracked series
./scripts/build.sh                   # Build bootstub, RAM boot, 16M opt2, sysupgrade & manifest
./scripts/verify.sh                  # Run offline verification gates
```

Environment overrides:
- `OPENWRT_VERSION` / `OPENWRT_SERIES`: override pinned version from `versions.sh`
- `OPENWRT_MIRROR`: custom OpenWrt download mirror (default: `https://downloads.openwrt.org`)
- `OPENWRT_IB_DIR`: path to a pre-extracted OpenWrt `ramips/mt7620` ImageBuilder
- `OPENWRT_PACKAGES`: custom package list passed to ImageBuilder
- `UPDATE_REPO`: embed `OWNER/REPO` into `/etc/wdr5620-update.conf` (set automatically in GitHub Actions)

### Output Artifacts (`out/`)

| File | Target | Notes |
|---|---|---|
| `tphead-chainloader.bin` | `0x028000..0x030000` (`32 KiB`) | `TPHEAD` + LZMA chainloader; stages kernel from `0xBC030000` into cached RAM via 32-bit reads and injects 5 GHz EEPROM from `0xBC01FA00` into DTB |
| `wdr5620-<ver>-initramfs-ramboot.bin` | RAM `0x80008000` | Self-relocating initramfs image for TFTP RAM boot |
| `wdr5620-<ver>-16m-opt2.bin` | Flash `0x028000+` | `tphead-chainloader.bin` + 64 KiB-aligned kernel `uImage` + SquashFS + `padjffs2` |
| `wdr5620-<ver>-squashfs-sysupgrade.bin` | `mtd4` (`firmware`, `0x030000+`) | Standard `sysupgrade` image with `fwtool` metadata (`tplink,tl-wdr5620-v4-16m`) |
| `SHA256SUMS` / `manifest.json` | Release metadata | Checksums and machine-readable index for `wdr5620-update` |

## Initial Installation (16 MiB Flash Upgrade)

1. Read and verify a backup of the stock 4 MiB SPI NOR chip (`0x000000..0x028000` must be preserved — `0x01F000..0x020000` holds the device MAC and 2.4 GHz / 5 GHz RF calibration).
2. Program the replacement 16 MiB chip with your preserved `0x000000..0x028000` region followed by `out/wdr5620-<ver>-16m-opt2.bin` starting at offset `0x028000` (pad remaining tail to `0x1000000` with `0xFF`), then read back and verify checksums.
3. Solder the 16 MiB chip and power on. Default management IP is `192.168.1.1` on LAN ports `0–3` (port `4` defaults to WAN).

## Updating from GitHub Releases

- **Packages (same release):** `apk update && apk upgrade` uses the official signed OpenWrt `25.12.x` repositories directly (stock kernel vermagic & ABI match upstream).
- **Firmware upgrades:** Use the included `wdr5620-update` helper (or LuCI **System → Backup / Flash Firmware** with `wdr5620-<ver>-squashfs-sysupgrade.bin`):

```sh
wdr5620-update --check          # Compare installed release against latest GitHub Release
wdr5620-update --apply          # Download, verify SHA-256, and run sysupgrade
wdr5620-update --apply -n       # Same, without preserving old config (recommended for 24.10 -> 25.12)
```

For forks or custom builds, pass `--repo OWNER/REPO` or set `UPDATE_REPO="OWNER/REPO"` in `/etc/wdr5620-update.conf`.

## Repository Layout

```text
versions.sh         Pinned OpenWrt release series and version
bootstub/           Freestanding MIPS32r2 LE RAM loader, chainloader, 5G EEPROM patcher, and unit tests
board/              DTS (4M / 16M) and rootfs overlay (switch setup, sysctl, boot tuning, wdr5620-update)
docs/               Hardware and flash layout reference
patches/            OpenWrt 25.12 board support patch
scripts/            Upstream sync, reproducible build, and offline verification harness
tools/              Image packer and inspector (including sysupgrade / fwtool metadata)
.github/workflows/  Automated GitHub Actions build, release, and daily upstream sync
```

## License

`GPL-2.0-or-later` — see [LICENSE](LICENSE). Files carrying `GPL-2.0-or-later OR MIT` SPDX headers may also be used under MIT.
