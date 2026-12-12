@echo off
rem ---------------------------------------------------------------------------
rem deploy-windows.cmd - put Windows onto the CM5-IO eMMC from this WinPE.
rem
rem Why not Windows Setup: Windows 11 23H2 Setup refuses a 29 GB disk and a
rem board with no TPM 2.0 or Secure Boot, and Setup would give the installed
rem system a BCD without testsigning -- which it needs from the very first
rem boot, because the eMMC driver it boots through (dwcsdhc) is test-signed.
rem Applying the image with DISM from here has none of those problems, and
rem this WinPE already runs the eMMC driver, so the disk is visible.
rem
rem What it does, in order, stopping at the first thing that is not as
rem expected:
rem   1. find the eMMC: exactly one disk whose PNP id starts SD\ (USB and NVMe
rem      disks do not), of 28 GB or more (32, 64 or 128 GB parts), whose
rem      first partition is the firmware region: starts at sector 64,
rem      64 MiB long (the layout CM5IO-emmc.img ships). That partition holds
rem      the idblock and the UEFI firmware and is never touched.
rem   2. find the Windows image: \install.wim or \sources\install.wim (or
rem      .esd) on any volume, and ask which edition.
rem   3. ask for a typed confirmation, then delete every partition after the
rem      first and create ESP + MSR + Windows in the space they leave.
rem   4. dism /apply-image (compact), dism /add-driver with the drivers on
rem      this stick, bcdboot, testsigning on in the new BCD, and BypassNRO
rem      so OOBE does not insist on a network.
rem
rem TaishanPi 1M (RK3566, told by its eMMC HID RKCP6D40): an eMMC of 14 GB or
rem more, the 1M firmware layout (partition 1 at sector 64, 20416 sectors;
rem partition 2 at sector 20480, 10240 sectors, which holds the UEFI
rem variables; both kept), Windows 11 24H2 and later allowed (Cortex-A55 is
rem ARMv8.2), the RK3566 driver set (woa-drivers-rk3566\tspi1m-drivers.txt,
rem made from drivers.tsv by winpe.yml), the USB 2.0 Type-A driver
rem (woa-drivers-24h2\rkcp0d20-ehci on 26100 and later, otherwise worproject's
rem usbehci_nointerlocked if the user put it in woa-drivers-3rdparty; see
rem ehci-3rdparty.ps1), and a fixed 2 GB page file. Other boards: unchanged.
rem
rem RK3566 Wi-Fi and Bluetooth (AP6212, BCM43430): bcm4345bt from
rem woa-drivers, bcmwlwifi from woa-drivers-rk3566 (Windows 11 only), and the
rem Broadcom firmware from woa-firmware\brcm if firmware-43430.sh put it on
rem the stick (this repository does not ship it). Without it, the installed
rem Windows runs install-firmware.ps1 -Chip 43430 later. See :extras3566.
rem
rem Usage: from the WinPE command prompt, run this file from the stick.
rem   deploy-windows.cmd                   as above
rem   deploy-windows.cmd /branch-drivers   RK3566 only: also every package in
rem                                        woa-drivers-branch (drivers from
rem                                        branches not merged yet, for a
rem                                        board test). Off by default.
rem
rem "deploy-windows.cmd /drivers3566 <W:> <build> [/branch-drivers]": only the
rem RK3566 driver step (the list, Wi-Fi, firmware, USB 2.0 Type-A port), into
rem the Windows at <W:>. add-drivers.cmd runs it.
rem
rem "deploy-windows.cmd /sizecheck <bytes> [<min GB>]" only runs the size
rem decision of step 1 on that byte count, prints GB=<n> and exits 0 when it
rem would be taken, 1 when not. CI runs it (tools/woa-deploy/tests/size-check.ps1).
rem ---------------------------------------------------------------------------
setlocal enabledelayedexpansion

if /i "%~1"=="/sizecheck" (
  set "SIZE=%~2"
  set "MINGB=%~3"
  call :sizegb
  set RC=!errorlevel!
  echo GB=!GB!
  exit /b !RC!
)
rem "deploy-windows.cmd /extras3566 <W:> <build> [/branch-drivers]": only the
rem RK3566 Wi-Fi, firmware and branch-driver step, into the Windows at <W:>.
rem add-drivers.cmd runs it.
if /i "%~1"=="/extras3566" (
  set STICK=%~d0
  if not defined LOG set LOG=%~d0\woa-deploy\add-drivers.log
  set BNUM=%~3
  set BRANCHDRV=
  if /i "%~4"=="/branch-drivers" set BRANCHDRV=1
  call :extras3566 %~2
  exit /b !errorlevel!
)
if /i "%~1"=="/drivers3566" (
  set STICK=%~d0
  set DRIVERS=%~d0\woa-drivers
  if not defined LOG set LOG=%~d0\woa-deploy\add-drivers.log
  set BNUM=%~3
  set BRANCHDRV=
  if /i "%~4"=="/branch-drivers" set BRANCHDRV=1
  call :drivers3566 %~2
  exit /b !errorlevel!
)
set BRANCHDRV=
if /i "%~1"=="/branch-drivers" set BRANCHDRV=1

set HERE=%~dp0
set STICK=%~d0
set DRIVERS=%~d0\woa-drivers
set LOG=%~d0\woa-deploy\deploy.log
echo woa-rk3576 deploy, %DATE% %TIME% > "%LOG%"

for %%L in (S W) do (
  if exist %%L:\ (
    echo Drive letter %%L: is already in use. Unassign it or reboot, then retry.
    goto :fail
  )
)
if not exist "%DRIVERS%\dwcsdhc\dwcsdhc.inf" (
  echo No driver packages at %DRIVERS%. This stick was not built with them.
  goto :fail
)
set SOC=RK3576
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP6D40 >nul 2>&1 && set SOC=RK3566
echo soc=%SOC% >> "%LOG%"
if "%SOC%"=="RK3566" (
  set MINGB=14
  set FIRSTDEL=3
) else (
  set FIRSTDEL=2
)

rem --- 1. the eMMC ----------------------------------------------------------
set DISK=
set NDISK=0
for /f "tokens=2 delims==" %%a in ('wmic diskdrive where "PNPDeviceID like 'SD\\%%'" get Index /value 2^>nul ^| find "="') do (
  for %%b in (%%a) do (
    set DISK=%%b
    set /a NDISK+=1
  )
)
if not "%NDISK%"=="1" (
  echo Expected exactly one SD/eMMC disk, found %NDISK%. Stopping.
  echo Is the SD card still in the slot? Take it out and retry.
  goto :fail
)

set SIZE=
for /f "tokens=2 delims==" %%a in ('wmic diskdrive where "Index=%DISK%" get Size /value ^| find "="') do for %%b in (%%a) do set SIZE=%%b
call :sizegb || goto :badsize

set P0OFF=
set P0SIZE=
for /f "tokens=1,2 delims==" %%a in ('wmic partition where "DiskIndex=%DISK% and Index=0" get StartingOffset^,Size /value ^| find "="') do (
  for %%c in (%%b) do (
    if /i "%%a"=="StartingOffset" set P0OFF=%%c
    if /i "%%a"=="Size" set P0SIZE=%%c
  )
)
if "%SOC%"=="RK3566" goto :fw3566
if not "%P0OFF%"=="32768" goto :badfw
if not "%P0SIZE%"=="67076096" goto :badfw

echo.
echo eMMC: disk %DISK%, about %GB% GB. Firmware partition found at sector 64,
echo 64 MiB. It will be kept.
:fwok
echo disk=%DISK% size=%SIZE% p0=%P0OFF%/%P0SIZE% >> "%LOG%"

rem --- 2. the Windows image --------------------------------------------------
set WIM=
for %%d in (C D E F G H I J K L M N O P Q R T U V Y Z) do (
  if not defined WIM (
    for %%f in ("%%d:\install.wim" "%%d:\sources\install.wim" "%%d:\install.esd" "%%d:\sources\install.esd") do (
      if not defined WIM if exist %%f set WIM=%%~f
    )
  )
)
if not defined WIM (
  echo No install.wim or install.esd found on any volume.
  echo Copy it from the Windows 11 23H2 ARM64 ISO ^(sources\install.wim^)
  echo to a partition on this stick that is exFAT or NTFS, then retry.
  goto :fail
)
echo.
echo Image: %WIM%
dism /English /Get-ImageInfo /ImageFile:"%WIM%"
echo.
set /p IDX=Which index to install (for example the one named Windows 11 Pro)?
if "%IDX%"=="" goto :fail
dism /English /Get-ImageInfo /ImageFile:"%WIM%" /Index:%IDX% > "%TEMP%\img.txt" 2>&1 || (
  echo Index %IDX% is not in this image.
  goto :fail
)
rem find is case-sensitive unless told otherwise, and on 2026-10-01 a check
rem for "ARM64" missed a genuine ARM64 image. Read the value, compare it /i.
set ARCH=
for /f "tokens=2 delims=:" %%a in ('type "%TEMP%\img.txt" ^| find /i "Architecture"') do (
  for %%b in (%%a) do set ARCH=%%b
)
if /i not "%ARCH%"=="arm64" (
  echo Index %IDX% reports architecture "%ARCH%", not arm64. What DISM said:
  type "%TEMP%\img.txt"
  goto :fail
)
rem "Version : 10.0.22621" -> the fifth token, split on dots and spaces.
rem This WinPE has find.exe but no findstr.exe (seen 2026-10-01), and sort.exe
rem is not something to count on either; use only find.
set BUILD=
for /f "tokens=5 delims=. " %%v in ('type "%TEMP%\img.txt" ^| find /i "Version :"') do (
  if not defined BUILD set BUILD=%%v
)
if not defined BUILD (
  echo Could not read the image's build number.
  goto :fail
)
set /a BNUM=%BUILD% 2>nul
if %BNUM% LSS 10000 (
  echo Could not read the image's build number ^(got "%BUILD%"^). What DISM said:
  type "%TEMP%\img.txt"
  goto :fail
)
if not "%SOC%"=="RK3566" if %BNUM% GTR 25999 (
  echo This image is build %BNUM%. RK3576 is ARMv8.0: Windows 11 24H2
  echo ^(26100^) and later cannot run on it. Use 23H2 ^(22631^) or Windows 10.
  goto :fail
)
echo Build %BNUM%, %ARCH%.
type "%TEMP%\img.txt" >> "%LOG%"

rem --- 3. confirm, then partition --------------------------------------------
echo.
if "%SOC%"=="RK3566" (
  echo ======================================================================
  echo  About to DELETE every partition on disk %DISK% after the two firmware
  echo  ones, and install Windows into that space. Everything in them is lost.
  echo  The firmware partitions ^(sector 64 to 30719^) are not touched.
  echo ======================================================================
) else (
echo ======================================================================
echo  About to DELETE every partition on disk %DISK% after the firmware one,
echo  and install Windows into that space. Everything in them is lost.
echo  The firmware partition ^(sector 64, 64 MiB^) is not touched.
echo ======================================================================
)
set /p OK=Type ERASE to continue, anything else to stop:
if not "%OK%"=="ERASE" (
  echo Stopped. Nothing was changed.
  goto :end
)

> "%TEMP%\dp.txt" (
  echo select disk %DISK%
  echo list partition
)
diskpart /s "%TEMP%\dp.txt" > "%TEMP%\parts.txt"
type "%TEMP%\parts.txt" >> "%LOG%"

rem Count the partitions ("Partition ###" is the header), then delete from
rem the highest number down to 2: removing the last one never renumbers the
rem ones before it. Partition 1 stays (and 2 on RK3566).
set NPART=0
for /f "tokens=2" %%p in ('type "%TEMP%\parts.txt" ^| find "Partition "') do (
  if not "%%p"=="###" set /a NPART+=1
)
echo partitions before: %NPART% >> "%LOG%"
if %NPART% LSS 1 (
  echo diskpart listed no partitions on disk %DISK%. Stopping.
  goto :faillog
)
> "%TEMP%\dp.txt" echo select disk %DISK%
for /l %%i in (%NPART%,-1,%FIRSTDEL%) do (
  >> "%TEMP%\dp.txt" echo select partition %%i
  >> "%TEMP%\dp.txt" echo delete partition override
)
>> "%TEMP%\dp.txt" (
  echo create partition efi size=260
  echo format quick fs=fat32 label=System
  echo assign letter=S
  echo create partition msr size=16
  echo create partition primary
  echo format quick fs=ntfs label=Windows
  echo assign letter=W
  echo list partition
)
type "%TEMP%\dp.txt" >> "%LOG%"
diskpart /s "%TEMP%\dp.txt" >> "%LOG%" 2>&1 || goto :faillog
if not exist S:\ goto :faillog
if not exist W:\ goto :faillog

rem Re-check that partition 1 is still the firmware region, as diskpart saw it.
set P0OFF=
for /f "tokens=2 delims==" %%a in ('wmic partition where "DiskIndex=%DISK% and Index=0" get StartingOffset /value ^| find "="') do for %%c in (%%a) do set P0OFF=%%c
if not "%P0OFF%"=="32768" (
  echo The firmware partition is not where it was. Stopping before writing.
  goto :faillog
)

rem --- 4. apply, drivers, boot ------------------------------------------------
echo.
echo Applying the image. This takes a while on eMMC.
dism /English /Apply-Image /ImageFile:"%WIM%" /Index:%IDX% /ApplyDir:W:\ /Compact >> "%LOG%" 2>&1 || goto :faillog

if "%SOC%"=="RK3566" goto :drv3566
echo Adding the RK3576 drivers.
dism /English /Image:W:\ /Add-Driver /Driver:"%DRIVERS%" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || goto :faillog
goto :drvdone
:drv3566
call :drivers3566 W: || goto :faillog
:drvdone

echo Writing the boot files.
bcdboot W:\Windows /s S: /f UEFI >> "%LOG%" 2>&1 || goto :faillog
bcdedit /store S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on >> "%LOG%" 2>&1 || goto :faillog
if not exist S:\EFI\Boot\bootaa64.efi (
  mkdir S:\EFI\Boot 2>nul
  copy /y S:\EFI\Microsoft\Boot\bootmgfw.efi S:\EFI\Boot\bootaa64.efi >> "%LOG%" 2>&1
)

echo Making the eMMC's disk driver boot-start, and keeping sdbus off the eMMC.
rem The system disk is an SD-class device, served by the inbox sdstor, which
rem the image ships demand-start. Setup would make it boot-start; DISM does
rem not, and without it the first boot ends in INACCESSIBLE_BOOT_DEVICE.
reg load HKLM\WOASYS W:\Windows\System32\config\SYSTEM >> "%LOG%" 2>&1 || goto :faillog
set CS=1
for /f "tokens=3" %%v in ('reg query HKLM\WOASYS\Select /v Current ^| find "Current"') do set /a CS=%%v
reg add HKLM\WOASYS\ControlSet00!CS!\Services\sdstor /v Start /t REG_DWORD /d 0 /f >> "%LOG%" 2>&1
rem Disable the inbox sdbus. Firmware publishes the eMMC as _CID PNP0D40, so
rem sdbus matches it, and sdbus has BootFlags for SD-disk boots. If it ever
rem wins the eMMC controller during a boot, PnP records that binding and keeps
rem it on every later boot, and sdbus cannot drive this controller: seen
rem 2026-10-01 as INACCESSIBLE_BOOT_DEVICE with Enum\ACPI\RKCP0D40 on sdbus.
rem Nothing on this board needs it; the SD slot is dwcmshc.
reg add HKLM\WOASYS\ControlSet00!CS!\Services\sdbus /v Start /t REG_DWORD /d 4 /f >> "%LOG%" 2>&1
rem No hibernation and no Fast Startup. A Fast Startup shutdown hibernates
rem through the dump stack (hiber_dwcsdhc, which cannot reprogram the eMMC
rem clock in dump mode) and ended in WHEA_INTERNAL_ERROR 0x122 on 2026-10-01;
rem it also leaves NTFS marked hibernated, so nothing can write the volume
rem from Linux afterwards. PowerSimulateHiberBugcheck=0x40 is worproject's
rem workaround for the same WHEA shutdown crash on RK3588
rem (drivers/whea_shutdown_fix).
reg add HKLM\WOASYS\ControlSet00!CS!\Control\Power /v HibernateEnabled /t REG_DWORD /d 0 /f >> "%LOG%" 2>&1
reg add HKLM\WOASYS\ControlSet00!CS!\Control\Power /v HibernateEnabledDefault /t REG_DWORD /d 0 /f >> "%LOG%" 2>&1
reg add "HKLM\WOASYS\ControlSet00!CS!\Control\Session Manager\Power" /v HiberbootEnabled /t REG_DWORD /d 0 /f >> "%LOG%" 2>&1
reg add "HKLM\WOASYS\ControlSet00!CS!\Control\Session Manager" /v PowerSimulateHiberBugcheck /t REG_DWORD /d 0x40 /f >> "%LOG%" 2>&1
rem RK3566: 2 GB of RAM on a 16 GB eMMC. A fixed 2 GB page file, so Windows
rem does not grow one to fill the disk.
if "%SOC%"=="RK3566" reg add "HKLM\WOASYS\ControlSet00!CS!\Control\Session Manager\Memory Management" /v PagingFiles /t REG_MULTI_SZ /d "C:\pagefile.sys 2048 2048" /f >> "%LOG%" 2>&1
reg unload HKLM\WOASYS >> "%LOG%" 2>&1

echo Letting OOBE finish without a network.
reg load HKLM\WOAOFF W:\Windows\System32\config\SOFTWARE >> "%LOG%" 2>&1 || goto :faillog
reg add HKLM\WOAOFF\Microsoft\Windows\CurrentVersion\OOBE /v BypassNRO /t REG_DWORD /d 1 /f >> "%LOG%" 2>&1
reg unload HKLM\WOAOFF >> "%LOG%" 2>&1

echo.
echo Done. Log: %LOG%
echo Take the stick out and the SD card out, then reboot. The firmware's boot
echo menu should offer "Windows Boot Manager"; if it does not, pick the eMMC.
goto :end

:badsize
echo Disk %DISK% is %SIZE% bytes. Windows needs an eMMC of at least %MINGB% GB.
goto :fail
:badfw
echo Disk %DISK% partition 1 starts at %P0OFF% and is %P0SIZE% bytes long.
echo The firmware region should start at 32768 and be 67076096 bytes. This is
echo not the layout this script expects, so it will not touch the disk.
goto :fail
:sizegb
rem In: SIZE, a byte count as wmic gives it, and MINGB (28 when not set).
rem Out: GB, the whole GB (1e9 bytes) in it, and exit 0 when it is MINGB GB
rem or more. set /a is 32-bit and
rem a byte count from 100 GB up has 12 digits, so GB is the digits before
rem the last nine, never the bytes. No upper bound: the CM5 and the
rem TaishanPi 3M come with 32, 64 or 128 GB, and the SD\ PNP id and the
rem firmware partition are what make the disk the eMMC.
set GB=
if not defined MINGB set MINGB=28
if "!SIZE!"=="" exit /b 1
set NONDIG=!SIZE!
for %%d in (0 1 2 3 4 5 6 7 8 9) do if defined NONDIG set NONDIG=!NONDIG:%%d=!
if defined NONDIG exit /b 1
if "!SIZE:~0,1!"=="0" exit /b 1
rem Under 1 GB (fewer than 10 digits), or 1e16 bytes and up (nonsense).
if "!SIZE:~9,1!"=="" exit /b 1
if not "!SIZE:~16,1!"=="" exit /b 1
set /a GB=!SIZE:~0,-9!
if !GB! LSS !MINGB! exit /b 1
exit /b 0

:fw3566
rem The TaishanPi 1M firmware image's GPT: loader at sector 64 (20416
rem sectors), uboot at 20480 (10240 sectors, the UEFI variables in it).
set P1OFF=
set P1SIZE=
for /f "tokens=1,2 delims==" %%a in ('wmic partition where "DiskIndex=%DISK% and Index=1" get StartingOffset^,Size /value ^| find "="') do (
  for %%c in (%%b) do (
    if /i "%%a"=="StartingOffset" set P1OFF=%%c
    if /i "%%a"=="Size" set P1SIZE=%%c
  )
)
if not "%P0OFF%"=="32768" goto :badfw
if not "%P0SIZE%"=="10452992" goto :badfw
if not "%P1OFF%"=="10485760" goto :badfw
if not "%P1SIZE%"=="5242880" goto :badfw
echo.
echo eMMC: disk %DISK%, about %GB% GB, RK3566. Firmware partitions found at
echo sectors 64 and 20480. They will be kept.
echo p1=%P1OFF%/%P1SIZE% >> "%LOG%"
goto :fwok

:drivers3566
rem %1 = the target Windows drive (W:). BNUM = its build. Every line of
rem tspi1m-drivers.txt is "<dir> <first build> <last build>"; a driver whose
rem builds cover BNUM is added from woa-drivers, woa-drivers-rk3566 or
rem woa-audio, the first that has its folder.
set TGT=%~1
set LIST=%STICK%\woa-drivers-rk3566\tspi1m-drivers.txt
if not exist "%LIST%" (
  echo No woa-drivers-rk3566\tspi1m-drivers.txt on this stick: it was not built
  echo with the RK3566 drivers. Use a newer winpe.yml stick.
  exit /b 1
)
echo Adding the RK3566 drivers.
for /f "usebackq eol=# tokens=1-3" %%a in ("%LIST%") do (
  if %BNUM% GEQ %%b if %BNUM% LEQ %%c (
    call :add3566 %%a || exit /b 1
  )
)
rem The brightness tool of the 3.1in screen's backlight (gp7101).
if exist "%STICK%\woa-drivers-rk3566\gp7101\brightness.ps1" (
  mkdir %TGT%\woa-tools 2>nul
  copy /y "%STICK%\woa-drivers-rk3566\gp7101\brightness.ps1" %TGT%\woa-tools\ >> "%LOG%" 2>&1 || exit /b 1
)
call :extras3566 %TGT% || exit /b 1
rem The USB 2.0 Type-A port (EHCI, ACPI\RKCP0D20). From 26100 the inbox
rem usbehci takes NoInterlockedOpOnCommonBuffers and our INF-only package
rem sets it. Before that it needs worproject's patched usbehci, which we do
rem not ship: only if the user put it on the stick, and only if they agree.
if %BNUM% GEQ 26100 (
  if exist "%STICK%\woa-drivers-24h2\rkcp0d20-ehci\rkcp0d20-ehci.inf" (
    echo Adding rkcp0d20-ehci ^(USB 2.0 Type-A port^).
    dism /English /Image:%TGT%\ /Add-Driver /Driver:"%STICK%\woa-drivers-24h2\rkcp0d20-ehci" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
  ) else (
    echo No woa-drivers-24h2\rkcp0d20-ehci on this stick: the USB 2.0 Type-A
    echo port will have no driver.
  )
  exit /b 0
)
set EHCI=%STICK%\woa-drivers-3rdparty\usbehci_nointerlocked
if not exist "%EHCI%\usbehci_nointerlocked.inf" (
  echo No woa-drivers-3rdparty\usbehci_nointerlocked on this stick: the USB 2.0
  echo Type-A port will have no driver. See ehci-3rdparty.ps1.
  exit /b 0
)
echo.
echo Found %EHCI%.
echo It is worproject's patched Microsoft usbehci, a third-party driver that
echo woa-rk3576 does not ship. Without it the USB 2.0 Type-A port has no driver
echo on this Windows build; with the inbox one it crashes Windows.
set YN=
set /p YN=Add it to the installed Windows? [Y/n]
if /i "%YN%"=="n" (
  echo Skipped.
  exit /b 0
)
echo ehci=%EHCI% >> "%LOG%"
dism /English /Image:%TGT%\ /Add-Driver /Driver:"%EHCI%" /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
exit /b 0

:add3566
rem %1 = a driver folder name, TGT = the target drive.
for %%r in (woa-drivers woa-drivers-rk3566 woa-audio) do (
  if exist "%STICK%\%%r\%~1\" (
    echo   %~1
    echo driver %%r\%~1 >> "%LOG%"
    dism /English /Image:%TGT%\ /Add-Driver /Driver:"%STICK%\%%r\%~1" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
    exit /b 0
  )
)
echo   %~1 is not on this stick, skipped.
exit /b 0

:extras3566
rem %1 = the target Windows drive (W:). BNUM = its build, BRANCHDRV = 1 to
rem add woa-drivers-branch too. Wi-Fi: bcmwlwifi (WiFiCx, models from 22000)
rem lives in woa-drivers-rk3566, outside woa-drivers, so neither the WinPE
rem image nor an RK3576 deploy takes it.
set TGT=%~1
set W11=%STICK%\woa-drivers-rk3566\bcmwlwifi
if %BNUM% LSS 22000 (
  echo No Wi-Fi driver on this stick for build %BNUM%, skipped.
) else if exist "%W11%\bcmwlwifi.inf" (
  echo Adding bcmwlwifi ^(Wi-Fi, BCM43430^).
  dism /English /Image:%TGT%\ /Add-Driver /Driver:"%W11%" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
) else (
  echo No woa-drivers-rk3566\bcmwlwifi on this stick: no Wi-Fi driver.
)
rem The Broadcom Wi-Fi firmware and the Bluetooth patchram. Not part of this
rem repository: firmware-43430.sh downloads them (pinned, SHA-256 checked)
rem onto the stick, into woa-firmware\brcm. The drivers read them from
rem System32\drivers\brcm.
set FW=%STICK%\woa-firmware\brcm
set FWN=0
for %%f in (brcmfmac43430-sdio.bin brcmfmac43430-sdio.clm_blob brcmfmac43430-sdio.txt BCM43430A1.hcd) do (
  if exist "%FW%\%%f" set /a FWN+=1
)
if "%FWN%"=="4" (
  echo Copying the Wi-Fi firmware and Bluetooth patchram from woa-firmware\brcm.
  mkdir %TGT%\Windows\System32\drivers\brcm 2>nul
  for %%f in (brcmfmac43430-sdio.bin brcmfmac43430-sdio.clm_blob brcmfmac43430-sdio.txt BCM43430A1.hcd) do (
    copy /y "%FW%\%%f" %TGT%\Windows\System32\drivers\brcm\ >> "%LOG%" 2>&1 || exit /b 1
  )
) else (
  echo No Wi-Fi firmware on this stick ^(woa-firmware\brcm has %FWN% of 4 files^).
  echo Wi-Fi and Bluetooth need it: after the first boot run, as administrator,
  echo   powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43430
  echo from woa-drivers-rk3566\bcmwlwifi ^(it downloads them^), then restart.
)
echo firmware files %FWN% of 4 >> "%LOG%"
if not defined BRANCHDRV exit /b 0
rem /branch-drivers: every folder in woa-drivers-branch is a test-signed
rem package from a branch that is not merged yet (winpe.yml, run with
rem branch_drivers). For a board test only.
set BR=%STICK%\woa-drivers-branch
if not exist "%BR%\" (
  echo /branch-drivers: there is no woa-drivers-branch on this stick.
  exit /b 0
)
echo Adding the branch drivers ^(not merged, for a board test^):
for /d %%d in ("%BR%\*") do (
  echo   %%~nxd
  echo branch %%~nxd >> "%LOG%"
  dism /English /Image:%TGT%\ /Add-Driver /Driver:"%%~d" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
)
exit /b 0

:faillog
echo Something failed. Full log follows; it is also in %LOG%.
type "%LOG%"
if "%SOC%"=="RK3566" (
  echo If diskpart found no free space: the eMMC's GPT may still end at
  echo 16 MiB, where the firmware image left it. From Linux, sgdisk -e on the
  echo eMMC moves it to the end of the disk ^(the firmware is not touched^).
)
:fail
echo.
echo Nothing was installed.
:end
endlocal
