@echo off
rem install.cmd - install the RK3576 Windows driver package for one board.
rem
rem   install.cmd W:\ <board> [/optional]       into a Windows that is not
rem                                             running (applied from WinPE,
rem                                             or a mounted install.wim): DISM
rem   install.cmd /online <board> [/optional]   into this running Windows:
rem                                             install-online.ps1 trusts
rem                                             certs\*.cer, stages the drivers
rem                                             (pnputil /add-driver, never
rem                                             /install) and marks the devices
rem                                             to take them at the next boot;
rem                                             a task checks after that boot
rem                                             that they did (verify-bound.ps1)
rem
rem Which drivers go in depends on the target's Windows build:
rem boards\<board>-builds.txt (and -builds-optional.txt) give each driver the
rem builds it is for (drivers.tsv's os column), and the ones that cover the
rem build are installed: a Windows 10 build of a driver (dwc_eqos10) on
rem Windows 10, its Windows 11 build (dwc_eqos) from 22000. boards\skipped.txt
rem names what has no build for the target yet, and this says so.
rem
rem Wi-Fi (bcmwlwdi on Windows 10, bcmwlwifi on Windows 11, in the
rem selection; TaishanPi 3M, CM5-IO and TaishanPi 1M)
rem needs Broadcom firmware this package cannot carry: install-firmware.ps1
rem downloads it (pinned, SHA-256 checked) into the target's
rem System32\drivers\brcm, -Chip 43456, 43752 or 43430. /online runs it from
rem install-online.ps1; offline it runs here when PowerShell and a network
rem are there (not in a plain WinPE), and otherwise says to run it after the
rem first boot. Either way the drivers are installed. The same run fetches
rem the module's Bluetooth patchram for bcm4345bt, so it also runs when only
rem bcm4345bt is in the selection (Windows 11).
rem
rem <board> is tspi3m, cm5io, rock4d or tspi1m (TaishanPi 1M, RK3566).
rem boards\<board>.txt lists the driver
rem folders installed by default, boards\<board>-optional.txt the ones added
rem with /optional (untested on that board). manifest.json says what each is.
rem
rem Offline, DISM only adds the packages to the image's DriverStore. An
rem image that already has the SD/eMMC hosts (dwcsdhc, dwcmshc) installed
rem keeps their service ImagePath unless DISM moves it; that has not been
rem checked on a board (install-online.ps1 step 3b says why it matters:
rem dwcmshc is one service for the SD slot and the SDIO host). After the
rem first boot, install.cmd /online <board> points those services at the
rem newest staged image when they are not on it, and does nothing when they
rem are.
rem
rem The packages are test-signed: the Windows needs test signing on
rem (bcdedit /set testsigning on). Offline, the certificates are not trusted
rem by this script (Maskrom Studio writes them into the image); Windows then
rem still loads the drivers, Plug and Play may ask about the publisher once.
rem
rem Copyright (c) 2026 Ga Hing Woo ^<gahing@gahingwoo.com^>
rem SPDX-License-Identifier: GPL-2.0-only
setlocal enableextensions enabledelayedexpansion
set HERE=%~dp0
set T=%~1
set B=%~2
if "%T%"=="" goto :usage
if "%B%"=="" goto :usage
if not exist "%HERE%boards\%B%.txt" (
  echo There is no board %B% in this package ^(boards\%B%.txt^).
  exit /b 2
)
set OPTARG=%~3
set VER=unknown
if exist "%HERE%VERSION.txt" set /p VER=<"%HERE%VERSION.txt"
echo RK3576 driver package %VER%, board %B%.

if /i "%T%"=="/online" goto :online

if "%T:~-1%"=="\" set T=%T:~0,-1%
if not exist "%T%\Windows\System32\config\SYSTEM" (
  echo No Windows at %T%\ ^(no %T%\Windows\System32\config\SYSTEM^).
  exit /b 2
)
rem Which Windows: the build picks the drivers (:lists).
set BUILD=
reg load HKLM\RKDRVSW "%T%\Windows\System32\config\SOFTWARE" >nul 2>&1
if not errorlevel 1 (
  for /f "tokens=3" %%v in ('reg query "HKLM\RKDRVSW\Microsoft\Windows NT\CurrentVersion" /v CurrentBuildNumber 2^>nul ^| find "CurrentBuildNumber"') do set BUILD=%%v
  reg unload HKLM\RKDRVSW >nul 2>&1
)
if "%BUILD%"=="" (
  echo Could not read the Windows build of %T%\ ^(its SOFTWARE hive^); taking the Windows 11 ^(22000^) drivers.
  set BUILD=22000
)
call :lists %BUILD%
set E=0
for %%L in (%LISTS%) do (
  for /f "usebackq eol=# delims=" %%d in (%%L) do (
    echo Adding %%d.
    dism /English /Image:%T%\ /Add-Driver /Driver:"%HERE%drivers\%%d" /Recurse /ForceUnsigned >nul || (
      echo DISM could not add %%d ^(exit !errorlevel!^).
      set E=1
    )
  )
)
rem rk3xnvme in the selection (Windows 10): win10-nvme.cmd keeps stornvme off
rem the NVMe controller, where it faults (bugcheck 0x7E).
set NV=
for %%L in (%LISTS%) do findstr /x /i "rk3xnvme" %%L >nul 2>&1 && set NV=1
rem bcmwlwdi, bcmwlwifi or bcm4345bt in the selection: the module's firmware,
rem Wi-Fi files and Bluetooth patchram (see the top).
set WIFI=
for %%L in (%LISTS%) do findstr /x /i "bcmwlwdi bcmwlwifi bcm4345bt" %%L >nul 2>&1 && set WIFI=1
if exist "%SEL%" del "%SEL%" >nul 2>&1
if not "%E%"=="0" exit /b 1
if defined NV (
  call "%HERE%win10-nvme.cmd" %T%\ || exit /b 1
)
if defined WIFI call :wifi_firmware
echo RK3576 drivers %VER% added to %T%\.
echo If %T%\ already had RK3576 drivers: after its first boot, run install.cmd /online %B% once, which moves the SD/eMMC host services to the new image if DISM did not and removes the audio devices an older package left behind.
exit /b 0

:wifi_firmware
set CHIP=
if /i "%B%"=="tspi3m" set CHIP=43456
if /i "%B%"=="cm5io" set CHIP=43752
if /i "%B%"=="tspi1m" set CHIP=43430
if "%CHIP%"=="" exit /b 0
set FWLATER=after the first boot, from an administrator prompt with a network: powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip %CHIP% ^(then restart^)
call :native_ps
if not defined PS (
  echo Wi-Fi firmware and Bluetooth patchram not installed: no PowerShell here. Run it !FWLATER!.
  exit /b 0
)
echo Wi-Fi firmware and Bluetooth patchram ^(BCM%CHIP%^) into %T%\Windows\System32\drivers\brcm.
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%HERE%install-firmware.ps1" -Chip %CHIP% -WindowsDir "%T%\Windows"
if errorlevel 1 echo Wi-Fi firmware and Bluetooth patchram not installed. Run it !FWLATER!.
exit /b 0

:native_ps
rem PS = a native Windows PowerShell: from a 32-bit cmd (Windows 10 on Arm
rem may start an x86 one) System32 is redirected, Sysnative is the real one.
set PS=
if exist "%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe" (
  set "PS=%SystemRoot%\Sysnative\WindowsPowerShell\v1.0\powershell.exe"
) else if exist "%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" (
  set "PS=%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe"
)
exit /b 0

:lists
rem %1 = the build. Sets LISTS to the drivers for that build (a list file
rem written from boards\<board>-builds*.txt) and names what has no build for it.
set SEL=
if not exist "%HERE%boards\%B%-builds.txt" goto :lists_old
set SEL=%TEMP%\rk3576-drivers-%B%-%RANDOM%.txt
type nul > "%SEL%"
set BL="%HERE%boards\%B%-builds.txt"
if /i "%OPTARG%"=="/optional" set BL=%BL% "%HERE%boards\%B%-builds-optional.txt"
for %%L in (%BL%) do (
  if exist %%L for /f "usebackq eol=# tokens=1-3 delims=	" %%a in (%%L) do (
    if %1 GEQ %%b if %1 LEQ %%c >>"%SEL%" echo %%a
  )
)
set LISTS="%SEL%"
if %1 LSS 22000 (echo Windows build %1: the Windows 10 drivers.) else (echo Windows build %1: the Windows 11 drivers.)
if exist "%HERE%boards\skipped.txt" (
  for /f "usebackq eol=# tokens=1-4,* delims=	" %%a in ("%HERE%boards\skipped.txt") do (
    if %1 GEQ %%b if %1 LEQ %%c (
      echo ,%%d, | find ",%B%," >nul && echo Skipped %%a ^(%%e^): it has no driver for build %1 yet.
    )
  )
)
exit /b 0

:lists_old
rem A package from before boards\<board>-builds.txt: the two lists.
set OSK=
if %1 LSS 22000 set OSK=-win10
if not exist "%HERE%boards\%B%%OSK%.txt" set OSK=
set LISTS="%HERE%boards\%B%%OSK%.txt"
if /i "%OPTARG%"=="/optional" set LISTS=%LISTS% "%HERE%boards\%B%%OSK%-optional.txt"
echo Windows build %1.
exit /b 0

:online
net session >nul 2>&1 || (
  echo Run this from an administrator command prompt.
  exit /b 2
)
set OPT=
if /i "%~3"=="/optional" set OPT=-Optional
call :native_ps
if not defined PS set PS=powershell
"%PS%" -NoProfile -ExecutionPolicy Bypass -File "%HERE%install-online.ps1" -Board %B% %OPT%
exit /b %errorlevel%

:usage
echo Usage: install.cmd W:\ ^<board^> [/optional]
echo        install.cmd /online ^<board^> [/optional]
echo ^<board^>: tspi3m, cm5io, rock4d or tspi1m
exit /b 2
