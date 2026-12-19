# TP-Link TL-WDR5620 v4 (`hwVer:4.0`) Hardware Reference

## Specifications

| Component | Hardware | OpenWrt Driver |
|---|---|---|
| SoC | MediaTek MT7620A (MIPS32r2 24KEc LE, 580 MHz) | `ramips/mt7620` |
| 2.4 GHz | MT7620A integrated 2T2R 802.11b/g/n | `kmod-rt2800-soc` |
| 5 GHz | MediaTek MT7613BE (PCIe `14C3:7663`) | `kmod-mt7615e` + `kmod-mt7663-firmware-ap` |
| Switch | Realtek RTL8367S-CG (5×GbE, MDIO `phy-id = 29`) | `kmod-switch-rtl8367b` (`cpu_port = 7`, `extif2`) |
| RAM | 64 MiB DDR2 | — |
| Flash | 4 MiB SPI NOR (stock); 16 MiB SPI NOR (modded) | `jedec,spi-nor` |
| UART | UART0 (`ttyS0`), 57600 8N1, 3.3V TTL | `10000c00.uartlite` |

## Flash Partition Layout (16 MiB)

| Range | Size | Label | Access | Notes |
|---|---:|---|---|---|
| `0x000000..0x01F000` | `124 KiB` | `u-boot` | ro | Bootloader |
| `0x01F000..0x020000` | `4 KiB` | `profile-radio` | ro | `+0x000` MAC/profile, `+0x800` 2.4G EEPROM (`0x200` B), `+0xA00` 5G EEPROM (`0x600` B) |
| `0x020000..0x028000` | `32 KiB` | `config` | ro | Reserved |
| `0x028000..0x030000` | `32 KiB` | `tphead` | ro | `TPHEAD` (`0x200` B) + LZMA `bootstub` chainloader |
| `0x030000..0x1000000` | `16,192 KiB` | `firmware` | rw | `denx,uimage` + SquashFS + `rootfs_data` (JFFS2) |

Calibration data lives at `0x01F000..0x020000`. Do not overwrite the first `0x020000` bytes with a 128 KiB bootloader.

## GPIOs

| Signal | GPIO | DTS | Active |
|---|---|---|---|
| Reset button | 13 | `&gpio0 13` | Low |
| Status LED (green) | 42 | `&gpio2 2` | Low |
| WPS button | 44 | `&gpio2 4` | Low |
| RTL8367S reset | 60 | `&gpio2 20` | Low |
| Fault LED (red) | 72 | `&gpio3 0` | Low |

## Switch & MAC Mapping

- Internal MT7620 ESW (`switch0`) is disabled; external RTL8367S (`switch1`) connects via RGMII (`port@5`, fixed-link 1000M/FD) to CPU port `7`.
- Default VLANs: LAN (`eth0.1`) = `0 1 2 3 7t`, WAN (`eth0.2`) = `4 7t`.
- MAC offsets from `profile-radio` (`0x0`): LAN / 2.4 GHz = `base`, WAN = `base + 1`, 5 GHz = `base + 2`.

## 5 GHz EEPROM Injection

The 5 GHz calibration block at `0x01FA00` is `0x600` bytes (`0x7663` magic), whereas `mt76`'s `nvmem` path expects `0x4da8` bytes. The DTS defines a `0x600`-byte `mediatek,eeprom-data` placeholder (`WDR5620_5G_EEPRM`), which `bootstub` fills from `0xBC01FA00` before jumping to Linux.

## Recommended 16 MiB SPI NOR Chips (SOP-8 208mil)

| JEDEC ID | Models |
|---|---|
| `EF 40 18` | Winbond `W25Q128JV-IQ` / `W25Q128FV` / `W25Q128BV` |
| `C8 40 18` | GigaDevice `GD25Q128C` / `GD25Q128E` / `GD25Q128B` |
| `C2 20 18` | Macronix `MX25L12835F` / `MX25L12845E` / `MX25L12873F` |
| `20 BA 18` | Micron `N25Q128A` / `MT25QL128` |
| `01 20 18` | Spansion / Infineon `S25FL128P` / `S25FL129P` |

`EN25QH128A` (`1C 70 18`) is also supported by Linux `spi-nor` (`en25qh128`) and boots OpenWrt via the chainloader (bootloader TFTP flash write is limited on unrecognized JEDEC IDs; use OpenWrt `sysupgrade` or RAM-boot instead).
