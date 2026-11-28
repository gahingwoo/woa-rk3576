# RK3576 Windows driver package

English | [简体中文](README.zh-CN.md)

Every Windows driver for the RK3576 boards in one zip,
`rk3576-drivers-arm64-<version>.zip`, with one version and one install
script. Maskrom Studio installs it for the chosen board. Get it from
[release 0.6.3](https://github.com/gahingwoo/woa-rk3576/releases/tag/0.6.3)
(the [`ci` pre-release](https://github.com/gahingwoo/woa-rk3576/releases/tag/ci)
has the untested build of `main`).

## What is in it

`drivers.tsv` says which driver goes onto which board. In short:

- All boards: eMMC, SD/SDIO, GPIO, I2C, DMA, Ethernet, SPI, video decoder
  (VDPU383), SARADC keys, 40-pin UART, LEDs, audio (SAI bus, ES8388 codec,
  HDMI and codec endpoints), the no-driver devices (`rk3576-null`: RK806,
  pin controller, RTC, UART2, PCIe DBI), GPU (maliwddm) and NPU (rknpu).
- JLCLab (LCKFB) TaishanPi 3M: also the GT9271 touch screen and Bluetooth.
- CM5-IO and ROCK 4D: also the RK806 power button. ROCK 4D: the HAT EEPROM.
- CM5-IO and ROCK 4D on Windows 10 only: NVMe (`rk3xnvme`; the inbox
  stornvme faults there). Windows 10 installs also remove `stornvme.inf` from
  the DriverDatabase entry for `PCI\CC_010802` (`win10-nvme.cmd W:\`
  offline, the SYSTEM task online), see
  [its README](../../drivers/storage/rk3xnvme/README.md). A tool that runs
  DISM itself instead of `install.cmd` runs `win10-nvme.cmd W:\` after it.
- TaishanPi 3M and CM5-IO: Wi-Fi, with the lower filter `bwlsdflt.sys`:
  `bcmwlwdi` (WDI) on Windows 10, `bcmwlwifi` (WiFiCx) on Windows 11 up to
  23H2.
- TaishanPi 3M and CM5-IO: Bluetooth (`bcm4345bt`).
- Optional (`/optional`): Wi-Fi on the ROCK 4D (AIC8800D80, untested):
  `aic8800usb` (WiFiCx) on Windows 11 up to 23H2, `aic8800wdi` (WDI) on
  Windows 10. It needs the firmware (`install-firmware.ps1`) and Stage 2
  ([docs/dev/aic8800.md](../../docs/dev/aic8800.md)).

Windows 10 (19041 to 19045) and Windows 11 get the drivers for their
build: on Windows 10, Ethernet is `dwc_eqos10` (NetAdapterCx 2.0) instead of
`dwc_eqos`. `install.cmd` names any driver that has no build for the
target's Windows yet.

A driver whose device the firmware does not publish binds nothing.
The packages are test-signed; `certs\` holds the signers.

## Install

Test signing must be on (`bcdedit /set testsigning on`).

Into a running Windows, from an administrator prompt, then restart:

    install.cmd /online rock4d
    shutdown /r /t 0

This stages the drivers (`pnputil /add-driver`, never `/install`: nothing
starts now) and marks the devices with no driver or an older one for
reinstall at the next boot, including devices that are not present now
(they reinstall when they come back). It never marks the SD/eMMC hosts
(dwcsdhc, dwcmshc), which Windows may run from, nor the Ethernet adapter
unless it has no driver. For the SD/eMMC hosts it points the service's
ImagePath at the new package's `.sys` in the DriverStore instead, so every
device of the service loads the new image at the next boot. It does that
only when the new INF is the old one with a new DriverVer; otherwise the
new driver comes in with an offline install. The log has the command to
undo it from WinPE. While no device is bound to the new package, do not
delete it from the DriverStore (`pnputil /delete-driver`): the service runs
from it.

Two minutes after that restart a SYSTEM task (`rk3576-drivers-verify`)
checks that every marked device took its new driver, and every other
present device the package matches (one may come back under another
instance ID after the restart), and that `sc qc` shows the SD/eMMC host
services on their new image. A device that did not is
marked once more and needs one more restart: the task restarts Windows by
itself only when nobody is signed in, and otherwise says so (a message, a
notice at sign-in, the Application event log). Then it removes itself. Its
log is `%ProgramData%\RK3576\drivers\verify-bound.log`.

Updating from a package before 0.6.1 also leaves the old audio devices
(`CSAUDIO\RK&CLTR\0` and the like) behind, and Windows numbers the new
endpoints after them ("Microphone (4- Rockchip I2S Audio (WDM))"). The same
task removes the old non-present instances and their endpoints and
renumbers the names; they show at the next restart.

To see what would be marked, without changing anything:

    powershell -ExecutionPolicy Bypass -File install-online.ps1 -Board rock4d -Plan

Into a Windows that is not running (from WinPE, `W:` holds `W:\Windows`):

    install.cmd W:\ cm5io

DISM puts the packages into the image's DriverStore. Whether it moves an
existing SD/eMMC host service to the new image has not been checked on a
board: after the first boot, `install.cmd /online <board>` points it there
if it is not (and does nothing if it is), and removes the old audio
devices (see above).

The board is `tspi3m`, `cm5io` or `rock4d`.

## Wi-Fi firmware and Bluetooth patchram

The Broadcom firmware may not be redistributed, so it is not in the
package. `install-firmware.ps1` downloads it from pinned commits, checks its
SHA-256 and writes it to `System32\drivers\brcm`; files already there are
kept. It also fetches the Bluetooth patchram (`BCM4345C5.hcd`,
`BCM4362A2.hcd`); without it the controller runs its ROM firmware.
`install.cmd` runs it when it installs `bcmwlwdi`, `bcmwlwifi` or `bcm4345bt`: online always,
offline when PowerShell and a network are there (a plain WinPE has neither).
Otherwise run it after the first boot, as administrator, then restart:

    powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43456   (TaishanPi 3M)
    powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43752   (CM5-IO)

Windows PowerShell is x86 on Windows 10 on Arm; the script then writes
through `Sysnative`, so the files reach the real `System32`.

A copy is in `drivers\bcmwlwdi` and `drivers\bcmwlwifi` too, for tools that stage only the driver
folders (Maskrom Studio's first boot runs it from there). The INF does not
list it, so the catalog and DISM or pnputil ignore it.

## Windows 10 board check (ROCK 4D)

Not run on a ROCK 4D yet. After `install.cmd W:\ rock4d` into a 19045
image (or `/online` plus a restart):

1. `pnputil /enum-devices /problem` lists no RK3576 device (code 10, 31, 39).
2. `Get-PnpDevice -PresentOnly | ? Status -ne OK` is empty apart from devices
   with no driver on purpose.
3. NVMe: the disk is on `rk3xnvme`, not stornvme; copy a few GB to it and
   back without a bugcheck.
4. Ethernet (`dwc_eqos10`): DHCP address, ping the gateway.
5. Power button (`rk806pwrkey`) does what Power Options says; LEDs
   (`rkled`) blink; `tools\eeprom` reads the HAT EEPROM (`rkeeprom`).
6. HDMI audio and the codec play; SARADC keys and headphone detect work;
   `vdpu383test` decodes; the 40-pin UART and SPI samples run.
7. Front USB ports and Bluetooth (in-box drivers): a keyboard works, a phone
   pairs.

Keep `AutoReboot=0` and a rescue Windows for the first boot, so a bugcheck
stays readable.

## Building it

`.github/workflows/drivers.yml` builds and signs this repository's drivers
from the same commit (`build-woa.ps1`), takes maliwddm and rknpu from the
latest successful builds of wddm-mali-g52 and woa-rk3576-npu, and runs
`assemble.py`, which fails if a driver Windows 10 gets asks for more than
KMDF 1.31 (a warning for the GPU and NPU). `test_assemble.py` tests it; the workflow also plans an
online install of each board on a Windows runner, and `test_online.ps1`
runs the follow-up check against made-up devices.
