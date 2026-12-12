# Windows on the JLCLab (LCKFB) TaishanPi 1M

English | [简体中文](tspi1m-windows.zh-CN.md)

Windows 11 on the TaishanPi 1M (RK3566, 2 GB RAM, 16 GB eMMC), installed to
the eMMC from a WinPE stick. Not a release yet: this is the board-test path.

![Windows 11 on the TaishanPi 1M: Settings, About](../imgs/tspi1m-win11-about.png)

## You need

- The 1M UEFI firmware on the eMMC:
  [quartz64_uefi](https://github.com/gahingwoo/quartz64_uefi/releases)
  v2.3-tspi1m.2 or later (the touch screen needs it).
- The WinPE stick from this repository's `winpe.yml` (the `ci` release
  image or a run's `winpe-arm64-22621-img`), with an NTFS or exFAT
  partition for the Windows image.
- An official Windows 11 ARM64 image: 23H2 (22631) or 24H2 and later both
  work (22631 IoT Enterprise is tested). On 23H2 the USB-A port needs
  worproject's usbehci_nointerlocked: put it on the stick with
  `tools/woa-deploy/ehci-3rdparty.sh` and the deploy offers it. Third-party
  stripped images are not supported: WindowsSimplify 26120 loops in OOBE
  (msoobe 0x80070005).
- A heatsink on the SoC.

## Before you start: CPU clock

Windows has no CPU frequency scaling on this board. At the firmware default
(1.99 GHz) without a heatsink the SoC reaches 110 C and the thermal reset
(TSHUT) restarts the board, over and over.

In the firmware setup set **CPU Clock** to **Custom, 1416 MHz** and fit a
heatsink.

## Install

1. Put the Windows image on the stick (see [Get the image](#get-the-image)).
2. Optional, for Wi-Fi and Bluetooth from the first boot: from Linux,
   `bash tools/woa-deploy/firmware-43430.sh /media/you/WINPE`. It downloads
   the AP6212 firmware (pinned, SHA-256 checked) into `woa-firmware/brcm`.
3. Take any SD card out. Plug the stick into the **onboard USB-A port** and
   boot it.
4. At the WinPE prompt: `E:\woa-deploy\deploy-windows.cmd` (the stick's
   letter may differ). Pick the index named `Windows 11 Pro` (1 if you exported only Pro),
   type `ERASE`.
5. Remove the stick and reboot. OOBE needs no network.

Without step 2, after the first boot, as administrator:
`powershell -ExecutionPolicy Bypass -File E:\woa-drivers-rk3566\bcmwlwifi\install-firmware.ps1 -Chip 43430`
(needs a network), then restart.

## What is installed

eMMC, SD, GPIO, I2C, LEDs, ADC keys, Ethernet, the 3.1in screen's touch and
backlight, speaker audio, the power key (press: display off and on), Wi-Fi
(2.4 GHz) and Bluetooth (with the firmware), the USB 2.0 Type-A port.

Brightness, as administrator:
`powershell -ExecutionPolicy Bypass -File C:\woa-tools\brightness.ps1 -Percent 40`

## Known limits

- USB-A: only high-speed devices. Plug keyboards and mice through a USB 2.0
  hub or into the expansion board's ports.
- Windows disconnects Wi-Fi while Ethernet is connected (its default). To
  keep both, as administrator:
  `reg add HKLM\SOFTWARE\Policies\Microsoft\Windows\WcmSvc\GroupPolicy /v fMinimizeConnections /t REG_DWORD /d 0 /f`
- Touch cannot wake the screen once it is off (Windows design). Set
  **Turn off display** to **Never**.
- Display: Microsoft Basic Display only, no GPU driver. No screen rotation.
- No CPU frequency scaling (see above).

## Maintainer notes

### Driver package

The driver package has board id `tspi1m`:
`install.cmd W:\ tspi1m` (offline) or `install.cmd /online tspi1m`.

### Get the image

Microsoft's ARM64 download page offers 26H2 (build 26300, the 24H2 core
with an enablement package). 24H2 itself is no longer offered there. UUP
dump can build 24H2, but its conversion needs about 12 GB of free space.

On a Linux host with about 7 GB free:

1. In a browser open
   <https://www.microsoft.com/en-us/software-download/windows11arm64>,
   pick the multi-edition ISO for Arm64, English, and download it (about
   5 to 6 GB; the link is valid for 24 hours). Check it against the SHA-256
   on that page: `sha256sum Win11_*_Arm64.iso`.
2. Mount it and list the editions:

       sudo mkdir -p /mnt/iso
       sudo mount -o loop,ro Win11_*_Arm64.iso /mnt/iso
       wimlib-imagex info /mnt/iso/sources/install.wim   # or install.esd

3. Export only `Windows 11 Pro` (index N from step 2) to the stick's NTFS
   partition (here WINESD); no copy of the image stays on the host:

       sudo mkdir -p /media/you/WINESD/sources
       sudo wimlib-imagex export /mnt/iso/sources/install.wim N \
           /media/you/WINESD/sources/install.wim --compress=LZX
       sudo umount /mnt/iso

   One Pro index is about 4 to 5 GB and fits the 8 GB partition. Delete the
   ISO afterwards if space is short.

Pick Pro: it needs no key to install, and a local account works.
Avoid the N and Single Language editions.
