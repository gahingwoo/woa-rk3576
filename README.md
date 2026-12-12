# woa-rockchip

English | [简体中文](README.zh-CN.md)

[![CI](https://github.com/gahingwoo/woa-rockchip/actions/workflows/ci.yml/badge.svg)](https://github.com/gahingwoo/woa-rockchip/actions/workflows/ci.yml)
[![License: GPL-2.0](https://img.shields.io/badge/license-GPL--2.0-blue.svg)](LICENSE)

Windows on Arm drivers for Rockchip RK3576 boards (ArmSoM CM5-IO, JLCLab (LCKFB)
TaishanPi 3M, Radxa ROCK 4D) and the JLCLab (LCKFB) TaishanPi 1M (RK3566), and the WinPE image and scripts that install
Windows 11 23H2 on the eMMC (NVMe on the ROCK 4D). The firmware comes first:
[edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576#from-a-new-board-to-windows-or-linux).

![Windows 11 on the TaishanPi 3M's DSI screen in landscape, reporting 10 touch points](docs/imgs/tspi3m-win11-touch-landscape.png)

![Windows 11 on the JLCLab (LCKFB) TaishanPi 1M (RK3566): Settings, About](docs/imgs/tspi1m-win11-about.png)

## Install

1. Write the edk2-rk3576 firmware to the eMMC as the whole image (ROCK 4D:
   SPI NOR and NVMe, see [its notes](docs/INSTALL.md#radxa-rock-4d)).
2. Follow [docs/INSTALL.md](docs/INSTALL.md): WinPE stick from the
   [latest release](https://github.com/gahingwoo/woa-rockchip/releases/latest),
   `install.wim` from a Windows 11 23H2 ARM64 ISO, one script.

[Maskrom Studio](https://github.com/gahingwoo/maskrom-studio) does the same
install from a PC without a stick (CI only).

Then: [using the hardware](docs/features.md),
[adding and replacing drivers](docs/drivers.md),
[troubleshooting](docs/troubleshooting.md).

## Status

Windows 11 23H2 (22631). board-tested: seen working on that board.
CI only: builds in CI, not run on that board. not tried: not run on that
board. Use firmware [edk2-rk3576 0.6.2](https://github.com/gahingwoo/edk2-rk3576/releases/tag/0.6.2); everything here needs 0.5.0 or later.
The ROCK 4D runs Windows from its NVMe drive.

| Feature | Driver | CM5-IO | TaishanPi 3M | ROCK 4D | Note |
|---|---|---|---|---|---|
| eMMC (boot disk) | dwcsdhc | board-tested | board-tested | n/a | 32 GB CM5, 64 GB TaishanPi 3M; 64 and 128 GB CM5, 32 and 128 GB TaishanPi 3M: CI only |
| SD card | dwcmshc | board-tested | board-tested | not tried | |
| NVMe | inbox stornvme | board-tested | n/a | board-tested | ROCK 4D: the boot disk |
| USB-A | inbox usbxhci | board-tested | board-tested | not tried | |
| USB-C | inbox usbxhci | board-tested | board-tested | not tried | CM5-IO: USB 2.0. TaishanPi 3M: device attached at power-on only |
| Ethernet | dwc_eqos | board-tested | board-tested | board-tested | |
| GPIO, I2C, SPI, DMA | rk3xgpio, rk3xi2c, rk3xspi, pl330dma | board-tested | board-tested | not tried | drivers start |
| 40-pin header for apps | rk3xuart, inbox rhproxy | board-tested | board-tested | board-tested | off by default in firmware; [40-pin header](docs/pin40.md) |
| Display, framebuffer | inbox BasicDisplay | board-tested | board-tested | board-tested | one mode |
| Display, GPU | [wddm-mali](https://github.com/gahingwoo/wddm-mali) | board-tested | board-tested | board-tested | |
| Touch (DSI screen) | gt9271 | board-tested | board-tested | n/a | |
| Headphone jack, microphone | rk3xi2sbus, csaudiork3x, es8323 | n/a | board-tested | board-tested | ROCK 4D: jack detect (rk3xsaradc) not tried |
| HDMI audio | the same | board-tested | board-tested | board-tested | with wddm-mali |
| Bluetooth | bcm4345bt | board-tested | board-tested | none | no voice. CM5-IO: radio up, pairing not tried |
| Wi-Fi | bcmwlwifi (Windows 11), bcmwlwdi (Windows 10) | board-tested | board-tested | none | 2.4 GHz; 5 GHz fails on one router on channel 36. ROCK 4D: no driver for its AIC8800. [wireless](docs/dev/wireless.md) |
| NPU | [woa-rk3576-npu](https://github.com/gahingwoo/woa-rk3576-npu) | board-tested | board-tested | board-tested | CM5-IO: tested on Windows 10 |
| Video decoder (VDPU383) | vdpu383 | board-tested | board-tested | board-tested | test tool only, no players yet |
| ADC keys | [rk3xsaradc](drivers/adc/rk3xsaradc) | board-tested | board-tested | board-tested | TaishanPi 3M: Recovery key = power button |
| Power button (RK806) | [rk806pwrkey](drivers/input/rk806pwrkey) | board-tested | n/a | board-tested | |
| Board LEDs | [rkled](drivers/leds/rkled) | n/a | board-tested | board-tested | |
| Hardware watchdog | inbox (firmware WDAT) | board-tested | board-tested | board-tested | test with [wdthang](tools/wdthang) |
| RTC, PMIC, pin controller | [null](drivers/null) | board-tested | board-tested | board-tested | no driver needed, only names the devices |
| EEPROM | [rkeeprom](drivers/misc/rkeeprom) | n/a | n/a | board-tested | |

Each result is from one board. Details: [features](docs/features.md).

## Releases

[Release 0.6.3](https://github.com/gahingwoo/woa-rockchip/releases/tag/0.6.3)
carries the WinPE image (`woa-rk3576-winpe-0.6.3.img.xz`), one driver
package for all three boards (`rk3576-drivers-arm64-0.6.3.zip`, with
`install.cmd`), the tools (`rk3576-tools-arm64-0.6.3.zip`) and
`SHA256SUMS.txt`. Use it with firmware edk2-rk3576 0.6.2.

The [`ci`](https://github.com/gahingwoo/woa-rockchip/releases/tag/ci)
pre-release holds the WinPE image of the latest successful build of `main`
(`woa-rk3576-winpe-ci-<sha>.img.xz`). Every successful build replaces it and
it is untested as a whole. Use a tagged release unless you need a change
that is only on `main`. Maskrom Studio's CI tier uses it.

## For developers

[Architecture](docs/dev/architecture.md), [building](docs/dev/building.md),
[debugging](docs/dev/debugging.md), [crash dumps](docs/dev/crashdump.md),
[audio](docs/dev/audio.md), [display](docs/dev/display.md),
[wireless](docs/dev/wireless.md), [video decode](docs/dev/video-decode.md),
[EC20 4G](docs/dev/ec20.md), [history](docs/history/README.md).

## Acknowledgements

Thanks to [JLC](https://jlc.com/) (嘉立创) for sponsoring the JLCLab (LCKFB) TaishanPi 3M, its MIPI DSI screen, the fan and the EC20 4G module used for this work, and to [ArmSoM](https://www.armsom.org/) for sponsoring the CM5 module and the CM5-IO board.

The ported drivers are the work of the worproject Rockchip-Windows-Drivers
authors: Mario Bălănică (SD/eMMC), CoolStar (GPIO, I2C, DMA, audio) and Doug
Cook (Ethernet), building on Microsoft's driver samples.

## License

Code written for this repository is GPL-2.0-only ([LICENSE](LICENSE)).
Releases before this change were MIT and stay MIT. The ported drivers keep
their own licences, and RK3576 changes to them are made under the same
licence as the driver they change; see [THIRD_PARTY.md](THIRD_PARTY.md).
