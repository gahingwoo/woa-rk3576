@echo off
setlocal enabledelayedexpansion
rem ---------------------------------------------------------------------------
rem collect.cmd - everything we want to know from inside WinPE, in one pass.
rem
rem Called by autounattend.xml with the stick's drive letter as %1. Writes to
rem <stick>\woa-debug\out\, which is readable from Linux afterwards - mount the
rem stick and read the files. Nothing here writes outside that directory and
rem nothing here touches a disk.
rem
rem To add a probe: append a PROBE block. Keep each one on its own so a command
rem that does not exist in this WinPE build cannot take the rest down with it.
rem ---------------------------------------------------------------------------

set STICK=%~1
if "%STICK%"=="" set STICK=%~d0
set OUT=%STICK%\woa-debug\out
if not exist "%OUT%" mkdir "%OUT%" 2>nul

rem Every probe stamps the index with the time it finished.
rem
rem "the spinner turns very slowly" was the observation that finally
rem explained a whole day of intermittent failures -- the system was not
rem hung, it was starved, and it ended in a DRIVER_PNP_WATCHDOG bugcheck.
rem Slowness has to be measured, not felt: a probe that normally takes a
rem second and takes forty says where the time goes, and which one it is
rem narrows the cause. pnputil enumerating devices is the one to watch.
echo woa-rk3576 WinPE collection > "%OUT%\00-index.txt"
echo date: %DATE% %TIME% >> "%OUT%\00-index.txt"

rem --- PROBE: every device Windows enumerated, and whether a driver bound ----
rem This is the one that matters most right now. A device present with no
rem driver is a different problem from a device that never appeared at all.
pnputil /enum-devices > "%OUT%\10-devices.txt" 2>&1
echo   %TIME%  10-devices.txt >> "%OUT%\00-index.txt"

rem --- PROBE: the ACPI branch of the device tree ------------------------------
rem Shows what came out of the DSDT by _HID, including devices pnputil may
rem summarise away. RKCP0D40 is the eMMC, RKCPFE2C the SD slot, RKCP6543 the
rem GMAC, RKCP300x the GPIO/I2C/SPI blocks.
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI /s > "%OUT%\11-enum-acpi.txt" 2>&1
echo   %TIME%  11-enum-acpi.txt >> "%OUT%\00-index.txt"

rem --- PROBE: the PCI branch -------------------------------------------------
rem Empty here means the root bridge enumerated nothing behind it, which is a
rem firmware/ECAM question, not a driver one.
reg query HKLM\SYSTEM\CurrentControlSet\Enum\PCI /s > "%OUT%\12-enum-pci.txt" 2>&1
echo   %TIME%  12-enum-pci.txt >> "%OUT%\00-index.txt"

rem --- PROBE: storage as Setup sees it ---------------------------------------
echo list disk > "%OUT%\dp.txt"
echo list volume >> "%OUT%\dp.txt"
diskpart /s "%OUT%\dp.txt" > "%OUT%\20-diskpart.txt" 2>&1
echo   %TIME%  20-diskpart.txt >> "%OUT%\00-index.txt"
del "%OUT%\dp.txt" 2>nul

rem --- PROBE: Setup's own logs -----------------------------------------------
rem setuperr.log is short and names what Setup itself objected to.
if exist X:\Windows\Panther\setupact.log copy /y X:\Windows\Panther\setupact.log "%OUT%\30-setupact.log" >nul 2>&1
if exist X:\Windows\Panther\setuperr.log copy /y X:\Windows\Panther\setuperr.log "%OUT%\31-setuperr.log" >nul 2>&1

rem --- PROBE: drivers already staged in this WinPE ---------------------------
pnputil /enum-drivers > "%OUT%\40-drivers.txt" 2>&1
echo   %TIME%  40-drivers.txt >> "%OUT%\00-index.txt"

rem --- PROBE: what the PnP arbiter actually handed out ------------------------
rem HKLM\HARDWARE\RESOURCEMAP is the arbiter's output, not a device's wish
rem list: every allocated interrupt vector, memory range and port, by owner.
rem The Enum dumps above say what each device *asks* for; this says what the
rem machine actually granted, which is the only way to see why an allocation
rem could not be made. Added after a session where every requirement looked
rem satisfiable in isolation and the device still got CM_PROB_NORMAL_CONFLICT.
reg query HKLM\HARDWARE\RESOURCEMAP /s > "%OUT%\60-resourcemap.txt" 2>&1
echo   %TIME%  60-resourcemap.txt >> "%OUT%\00-index.txt"

rem --- PROBE: the firmware-described hardware tree ----------------------------
rem What Windows built from the ACPI tables before any driver ran.
reg query "HKLM\HARDWARE\DESCRIPTION\System" /s > "%OUT%\61-hw-description.txt" 2>&1
echo   %TIME%  61-hw-description.txt >> "%OUT%\00-index.txt"

rem --- PROBE: which ACPI tables Windows loaded, by signature ------------------
rem Confirms from the OS side that the tables the firmware installed are the
rem ones in use -- cheaper than inferring it from a build stamp.
reg query HKLM\HARDWARE\ACPI > "%OUT%\62-acpi-tables.txt" 2>&1

rem --- PROBE: devices with a problem, listed on their own ---------------------
pnputil /enum-devices /problem > "%OUT%\63-problem-devices.txt" 2>&1
echo   %TIME%  63-problem-devices.txt >> "%OUT%\00-index.txt"

rem --- PROBE: Setup's own PnP complaints --------------------------------------
rem setupact.log is copied whole above; this pulls the lines worth reading
rem first, so a 24 KB log does not have to be moved over a serial console.
rem WinPE ships find, not findstr -- findstr is not in boot.wim at all, and
rem the 2026-09-18 run produced nothing but "is not recognized".  find takes
rem one string per call, so loop over them.
type nul > "%OUT%\64-setupact-pnp.txt"
for %%S in ("pci" "resource" "arbit" "conflict" "nvme") do (
    echo. >> "%OUT%\64-setupact-pnp.txt"
    echo === %%~S === >> "%OUT%\64-setupact-pnp.txt"
    find /i %%S X:\Windows\Panther\setupact.log >> "%OUT%\64-setupact-pnp.txt" 2>&1
)

rem --- OPTIONAL: load our own drivers ----------------------------------------
rem Only runs if the packages are on the stick. Unsigned kernel drivers need
rem test signing enabled in the stick's BCD (bcdedit /store ... /set testsigning
rem on) and Secure Boot off, or drvload fails with a signature error - that
rem failure is itself a useful result, so it is recorded either way.
rem
rem What WinPE actually has, checked against the ADK 22621 boot.wim with
rem `wimlib-imagex dir` rather than assumed: msgpioclx.sys, SpbCx.sys,
rem sdport.sys, sdbus.sys and sdstor.sys are all present. An earlier note
rem here said GpioClx and SpbCx were absent and that gpio/i2c/spi therefore
rem could not load; that was wrong.
if exist "%STICK%\woa-debug\drivers" (
  echo drvload results > "%OUT%\50-drvload.txt"
  for /d %%D in ("%STICK%\woa-debug\drivers\*") do (
    for %%I in ("%%D\*.inf") do (
      echo ---- %%~nxI >> "%OUT%\50-drvload.txt"
      drvload "%%I" >> "%OUT%\50-drvload.txt" 2>&1
    )
  )
  rem re-run the device list so the before/after is visible in one place
  pnputil /enum-devices > "%OUT%\51-devices-after-drvload.txt" 2>&1
  rem Why drvload said "requires reboot": setupapi writes the reason here.
  rem A package whose service is already loaded, a boot-start driver of the
  rem same name in boot.wim, is one: the device then runs the old image.
  copy /y X:\Windows\INF\setupapi.dev.log "%OUT%\52-setupapi-dev.log" >nul 2>&1
)

rem --- PROBE: how many CPUs the kernel actually started ---------------------
rem One subkey per running processor. This read 1 for a long time; it should
rem now be 0..7 (MADT GICC CPU interface numbers).
reg query "HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor" > "%OUT%\70-cpus.txt" 2>&1
echo   %TIME%  70-cpus.txt >> "%OUT%\00-index.txt"

rem --- PROBE: the storage controllers, on their own -------------------------
rem 10-devices.txt has everything, but these are the two the whole storage
rem story turns on and they are worth having in a file of their own:
rem   ACPI\RKCP0D40  eMMC  (DWCMSHC; dwcsdhc from this repo)
rem   ACPI\RKCPFE2C  SD    (dw_mmc;  dwcmshc from this repo)
rem Three outcomes to tell apart: no driver bound at all (INF/hardware-id or
rem signing), bound but failed to start (the error code says why), or started
rem with no child (the controller is up and the card is not).
pnputil /enum-devices /class SDHost > "%OUT%\71-sdhost.txt" 2>&1
echo   %TIME%  71-sdhost.txt >> "%OUT%\00-index.txt"
rem Each host with its children: which controller an SD\ child, sdstor,
rem hangs under. RK3566 boards use RKCP6D40 / RKCP6E2C / RKCP6E2D.
for %%H in (RKCP0D40 RKCPFE2C RKCPFE2D RKCP6D40 RKCP6E2C RKCP6E2D) do (
  pnputil /enum-devices /deviceid "ACPI\%%H" /relations >> "%OUT%\71-sdhost.txt" 2>&1
)

rem --- PROBE: which third-party drivers are staged and loadable -------------
rem /enum-drivers lists the driver store; 40-drivers.txt has said "no published
rem driver packages" on every stock image. If the injected ones are missing
rem here, the question is the image, not the driver.
pnputil /enum-drivers > "%OUT%\72-drivers-staged.txt" 2>&1

rem --- PROBE: disks, again, after everything above --------------------------
echo list disk > "%OUT%\dp2.txt"
echo list volume >> "%OUT%\dp2.txt"
diskpart /s "%OUT%\dp2.txt" > "%OUT%\73-diskpart-late.txt" 2>&1
echo   %TIME%  73-diskpart-late.txt >> "%OUT%\00-index.txt"
del "%OUT%\dp2.txt" 2>nul

rem --- PROBE: every device one of our drivers binds -------------------------
rem One file with the status of each: bound or not, which driver, started or
rem the problem code. The drivers are the ones ported from worproject's RK3588
rem set, plus our SPI and the TaishanPi 3M touch screen:
rem   RKCP0D40 eMMC dwcsdhc   RKCPFE2C SD  dwcmshc   RKCP3002 GPIO rk3xgpio
rem   RKCP3001 I2C  rk3xi2c   ARMH0330 DMA pl330dma  RKCP6543 GMAC dwc_eqos
rem   RKCP3003 SPI  rk3xspi   RKCP9271 touch gt9271 (with vhf below it)
rem They keep no registry diagnostics; what they log goes to WPP and the
rem in-flight recorder, which WinPE cannot read back.
for %%H in (RKCP0D40 RKCPFE2C RKCP3002 RKCP3001 ARMH0330 RKCP6543 RKCP3003 RKCP9271 RKCP6D40 RKCP6E2C RKCP6E2D RKCP1ED0 RKCP0ADC RKCP6ADC) do (
  echo ===== ACPI\%%H >> "%OUT%\74-our-devices.txt"
  pnputil /enum-devices /deviceid "ACPI\%%H" /drivers >> "%OUT%\74-our-devices.txt" 2>&1
)
echo   %TIME%  74-our-devices.txt >> "%OUT%\00-index.txt"

rem --- PROBE: the two storage devices, in full ----------------------------
rem 11-enum-acpi.txt has these, buried in 200 KB. Their own file keeps the
rem fields that matter together: Service, LogConf/BootConfig (what the
rem arbiter granted), Device Parameters, and whether a child node exists.
rem A controller Started with no child under it is the shape both the eMMC
rem and the SD slot have been stuck in.
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP0D40" /s > "%OUT%\75-emmc-enum.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP6D40" /s >> "%OUT%\75-emmc-enum.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCPFE2C" /s > "%OUT%\76-sd-enum.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP6E2C" /s >> "%OUT%\76-sd-enum.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP6E2D" /s >> "%OUT%\76-sd-enum.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\SD" /s >> "%OUT%\76-sd-enum.txt" 2>&1
echo   %TIME%  75/76-storage-enum >> "%OUT%\00-index.txt"

rem --- PROBE: the GPIO controllers -----------------------------------------
rem rk3xgpio drives five of these, and the SD slot's card detect is a
rem GpioInt on \_SB.GPI0 routed through them. It is also the other suspect
rem for the DRIVER_PNP_WATCHDOG: a PnP callback that does not return starves
rem everything behind it, which is what "the spinner turns very slowly" is.
reg query "HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP3002" /s > "%OUT%\77-gpio-enum.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCP3002" >> "%OUT%\77-gpio-enum.txt" 2>&1
echo   %TIME%  77-gpio-enum >> "%OUT%\00-index.txt"

rem --- PROBE: services, and which of ours are running ----------------------
rem sc.exe is not in every WinPE (it is absent from the ADK 22621 image), so
rem read the service keys instead. Start and ErrorControl say how the driver
rem was meant to load; a driver that never loaded has no Enum subkey.
type nul > "%OUT%\78-services.txt"
for %%S in (dwcsdhc dwcmshc rk3xgpio rk3xi2c pl330dma dwc_eqos rk3xspi gt9271 vhf rkled rk3xsaradc) do (
  reg query "HKLM\SYSTEM\CurrentControlSet\Services\%%S" /s >> "%OUT%\78-services.txt" 2>&1
)
reg query "HKLM\SYSTEM\CurrentControlSet\Services\sdbus" /s >> "%OUT%\78-services.txt" 2>&1
reg query "HKLM\SYSTEM\CurrentControlSet\Services\sdstor" /s >> "%OUT%\78-services.txt" 2>&1
echo   %TIME%  78-services >> "%OUT%\00-index.txt"

rem --- PROBE: the network -----------------------------------------------------
rem dwc_eqos reads link state from the MAC's RGMII in-band status and never
rem touches MDIO, so whether the GMAC shows a link depends on the PHY sending
rem in-band status. With a cable plugged in, "Media disconnected" on the
rem DesignWare adapter means it does not.
ipconfig /all > "%OUT%\79a-ipconfig.txt" 2>&1
echo   %TIME%  79a-ipconfig >> "%OUT%\00-index.txt"

rem --- PROBE: the last bugcheck, if the firmware kept it -------------------
rem WinPE has no crash dump, but a bugcheck that happened before a warm
rem reboot can leave its code here. DRIVER_PNP_WATCHDOG is 0x1D5 and names
rem the stuck device object in its parameters.
reg query "HKLM\SYSTEM\CurrentControlSet\Control\CrashControl" /s > "%OUT%\79-crashcontrol.txt" 2>&1
echo   %TIME%  79-crashcontrol >> "%OUT%\00-index.txt"

rem =========================================================================
rem  EXPERIMENT: which USB request fails on the RK3566 EHCI (top port)?
rem =========================================================================
rem
rem TaishanPi 1M, 2026-12-11: with usbehci_nointerlocked on RKCP0D20 a USB
rem stick in the top port enumerates (descriptors and serial read), then
rem USBSTOR fails to start: code 10, 0xC0000001. Nothing on the stick says
rem which request failed. USBPORT and USBHUB log every URB with its USBD
rem status to ETW, so record them over an unplug/replug:
rem   SET_CONFIGURATION or GET_MAX_LUN failing   = still EP0, driver side
rem   bulk URB with XACT_ERROR / BABBLE / DEV_NOT_RESPONDING = wire, PHY, VBUS
rem   bulk URB that never completes (timeout/cancel) = schedule or interrupt
rem WinPE has wpr but no logman or tracerpt, and no USBPORT manifest, so the
rem .etl is decoded on a full Windows: tracerpt 90-usb2.etl -of XML.
rem Skipped when there is no RKCP0D20 with a driver (no usbehci package).
pnputil /enum-devices /deviceid "ACPI\RKCP0D20" | find /i "Started" >nul 2>&1
if not errorlevel 1 (
  setlocal disabledelayedexpansion
  > "%OUT%\usb2-trace.wprp" echo ^<?xml version="1.0" encoding="utf-8"?^>
  >>"%OUT%\usb2-trace.wprp" echo ^<WindowsPerformanceRecorder Version="1.0"^>^<Profiles^>
  >>"%OUT%\usb2-trace.wprp" echo ^<EventCollector Id="EC_Usb2" Name="usb2"^>^<BufferSize Value="256"/^>^<Buffers Value="64"/^>^</EventCollector^>
  >>"%OUT%\usb2-trace.wprp" echo ^<EventProvider Id="EP_UsbPort" Name="C88A4EF5-D048-4013-9408-E04B7DB2814A" Level="5"/^>
  >>"%OUT%\usb2-trace.wprp" echo ^<EventProvider Id="EP_UsbHub" Name="7426A56B-E2D5-4B30-BDEF-B31815C1A74A" Level="5"/^>
  >>"%OUT%\usb2-trace.wprp" echo ^<EventProvider Id="EP_Pnp" Name="9C205A39-1250-487D-ABD7-E831C6290539" Level="5"/^>
  >>"%OUT%\usb2-trace.wprp" echo ^<Profile Id="Usb2.Verbose.Memory" Name="Usb2" Description="USB2 stack" LoggingMode="Memory" DetailLevel="Verbose"^>^<Collectors^>^<EventCollectorId Value="EC_Usb2"^>^<EventProviders^>
  >>"%OUT%\usb2-trace.wprp" echo ^<EventProviderId Value="EP_UsbPort"/^>^<EventProviderId Value="EP_UsbHub"/^>^<EventProviderId Value="EP_Pnp"/^>
  >>"%OUT%\usb2-trace.wprp" echo ^</EventProviders^>^</EventCollectorId^>^</Collectors^>^</Profile^>^</Profiles^>^</WindowsPerformanceRecorder^>
  echo.
  echo ==========================================================
  echo  USB2 trace.  Close this window to skip it.
  echo ==========================================================
  echo.
  echo  Step 1 of 2: UNPLUG the USB stick from the TOP Type-A port,
  echo  wait two seconds, then press a key.
  pause
  pnputil /enum-devices /class USB /relations > "%OUT%\90-usb-before.txt" 2>&1
  wpr -cancel >nul 2>&1
  wpr -start "%OUT%\usb2-trace.wprp!Usb2" > "%OUT%\90-wpr.txt" 2>&1
  echo.
  echo  Step 2 of 2: PLUG the stick back into the TOP port, wait
  echo  fifteen seconds, then press a key.
  pause
  wpr -stop "%OUT%\90-usb2.etl" >> "%OUT%\90-wpr.txt" 2>&1
  pnputil /enum-devices /class USB /relations > "%OUT%\91-usb-after.txt" 2>&1
  pnputil /enum-devices /class DiskDrive >> "%OUT%\91-usb-after.txt" 2>&1
  endlocal
  echo   %TIME%  90/91 usb2-trace >> "%OUT%\00-index.txt"
)

rem =========================================================================
rem  EXPERIMENT: does the SD driver see the card come and go?
rem =========================================================================
rem
rem Everything above this line is automatic and is already on disk.  What
rem follows needs a hand on the SD card, so it pauses.  Closing the window
rem here loses nothing.
rem
rem Card detect reaches the SD driver as a GpioInt on \_SB.GPI0, so this
rem exercises dwcmshc and rk3xgpio together: the disk should appear, go, and
rem come back.  Remember the other thing a card in the slot has done on this
rem board: before 75c0f32 it made Windows crawl or bugcheck.
echo.
echo ==========================================================
echo  SD card experiment.  Close this window to skip it.
echo ==========================================================
echo.
echo  Step 1 of 3: make sure the SD card IS in the slot.
pause
echo list disk > "%OUT%\dp3.txt"
diskpart /s "%OUT%\dp3.txt" > "%OUT%\80-sd-before.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCPFE2C" /relations > "%OUT%\81-sd-dev-before.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCP6E2C" /relations >> "%OUT%\81-sd-dev-before.txt" 2>&1
echo   %TIME%  80/81 sd-before >> "%OUT%\00-index.txt"

echo.
echo  Step 2 of 3: EJECT the card now, wait two seconds, then press a key.
pause
diskpart /s "%OUT%\dp3.txt" > "%OUT%\82-sd-ejected.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCPFE2C" /relations > "%OUT%\83-sd-dev-ejected.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCP6E2C" /relations >> "%OUT%\83-sd-dev-ejected.txt" 2>&1
echo   %TIME%  82/83 sd-ejected >> "%OUT%\00-index.txt"

echo.
echo  Step 3 of 3: RE-INSERT the card, wait two seconds, then press a key.
pause
diskpart /s "%OUT%\dp3.txt" > "%OUT%\84-sd-reinserted.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCPFE2C" /relations > "%OUT%\85-sd-dev-reinserted.txt" 2>&1
pnputil /enum-devices /deviceid "ACPI\RKCP6E2C" /relations >> "%OUT%\85-sd-dev-reinserted.txt" 2>&1
echo   %TIME%  84/85 sd-reinserted >> "%OUT%\00-index.txt"
del "%OUT%\dp3.txt" 2>nul

echo.
echo  Done.  80 / 82 / 84 say whether the disk came and went; 81 / 83 / 85
echo  say whether the controller had a child device each time.
echo.

echo done >> "%OUT%\00-index.txt"
endlocal
