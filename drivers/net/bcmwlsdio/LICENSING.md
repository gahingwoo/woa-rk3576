# Licensing of this driver

bcmwlsdio is written for this repository and is licensed under
GPL-2.0-only, the licence in the [LICENSE](../../../LICENSE) file at the
repository root.

The chip and protocol files (`bwl_regs.h`, `bwl_sdio.c`, `bwl_chip.c`,
`bwl_bringup.c`, `bwl_fw.c`, `bwl_proto.c`, `bwl_ctl.c`, `bwl_wlan.c`,
`bwl_data.c`) follow OpenBSD's
`bwfm` driver (`sys/dev/ic/bwfm.c`, `bwfmreg.h`,
`sys/dev/sdmmc/if_bwfm_sdio.c`, `if_bwfm_sdio.h`): its register values,
structure layouts and the order of its bring-up steps. `bwfm` is
Copyright (c) 2010-2016 Broadcom Corporation and (c) 2016, 2017 Patrick
Wildt, under the ISC licence. The ISC licence permits use in a GPL-2.0
work provided the copyright and permission notice are kept. The full notice
is in `bwl_regs.h`, and each of the other files names it.

Linux's brcmfmac (`drivers/net/wireless/broadcom/brcm80211/brcmfmac`) is
also under the ISC licence (Broadcom). It was used to check `bwfm`'s values
and for the receive-abort sequence. The BCM43751/BCM43752 entry in the chip
table (`bwl_chip.c`) takes its RAM base and save/restore check from both
(they agree) and its SDIO settings (F2 block size, watermark and
message-busy control, "AOS no decode") from brcmfmac, which has them and
`bwfm` does not. The ARM CM3/SOCRAM handling for the BCM43430 (CPU
halt and release, RAM sizing, the bank 3 remap, the 64 KB save/restore
size, the `sr_control1` check) is in both and follows them; its firmware
names by revision and the optional CLM blob are brcmfmac's. No GPL-only
Linux code is used.

`wificx.cpp` and `netadapter.c` are aic8800usb's WiFiCx front end and
network adapter (this repository, GPL-2.0-only) on top of this core; the
802.11 conversions in `bwl_data.c` are aic8800usb's too.

Nothing from Microsoft's driver samples is used. The driver links against
the WDK's `sdbus.lib`, `ntstrsafe.lib` and `WificxTLVGenParse.lib` (the WDI
TLV library), as the other drivers here link
the WDK's libraries.

The firmware files the driver loads are not part of this repository; see
[docs/dev/wifi.md](../../../docs/dev/wifi.md#firmware-files).
