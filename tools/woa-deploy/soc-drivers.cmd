@echo off
rem ---------------------------------------------------------------------------
rem soc-drivers.cmd - add this stick's woa-drivers to an offline Windows,
rem leaving out the two packages that clash with worproject's on RK3588.
rem
rem   soc-drivers.cmd <Windows root, e.g. W:\> <drivers dir> <log>
rem   soc-drivers.cmd /plan <drivers dir>     (processor name in WOA_PLAN_CPU)
rem
rem edk2-rk3576 took its ACPI IDs from edk2-rk3588, so on an RK3588 board
rem (TaishanPi 4M, running worproject's Rockchip-Windows-Drivers) two of our
rem packages match a device they must not drive:
rem   dwcmshc  ACPI\RKCPFE2C  RK3576 SD slot. On RK3588 the SD slot too, but
rem                           ours refuses it (its clock register is the
rem                           RK3576 CRU's); worproject's dwcmshc drives it.
rem   rk3xspi  ACPI\RKCP3003  RK3576 SPI. On RK3588 the I2S controllers,
rem                           worproject's rk3xi2sbus.
rem worproject's INFs match the same hardware ID and set no FeatureScore, so
rem PnP ranks both the same and takes the newer DriverVer, usually ours: the
rem SD slot or the I2S would end up on a driver that refuses it. The INFs
rem cannot leave RK3588 out, the ID is the same on both SoCs. So on RK3588
rem these two are not added. Everything else is: the generic drivers serve
rem both SoCs and the rest match no ID the RK3588 firmware publishes.
rem
rem The SoC is the processor name the firmware puts in SMBIOS type 4
rem (HARDWARE\DESCRIPTION\System\CentralProcessor\0 ProcessorNameString:
rem "Rockchip RK3576", "Rockchip RK3588", "Rockchip RK3588S").
rem On any other SoC this is one DISM call over the whole folder, as before.
rem
rem /plan takes the processor name from WOA_PLAN_CPU, prints "add <dir>" or
rem "skip <dir>" for each driver folder, then "soc=<SoC>", and changes
rem nothing. CI runs it (tests/soc-drivers.ps1).
rem ---------------------------------------------------------------------------
setlocal enabledelayedexpansion
set SKIP3588=dwcmshc rk3xspi
set PLAN=
set CPU=
if /i "%~1"=="/plan" (
  set PLAN=1
  set "DRV=%~2"
  set "CPU=!WOA_PLAN_CPU!"
) else (
  set "IMG=%~1"
  set "DRV=%~2"
  set "LOG=%~3"
)
if not defined PLAN for /f "tokens=2,*" %%a in ('reg query "HKLM\HARDWARE\DESCRIPTION\System\CentralProcessor\0" /v ProcessorNameString 2^>nul ^| find "ProcessorNameString"') do set "CPU=%%b"

set SOC=other
if defined CPU if not "!CPU:RK3588=!"=="!CPU!" set SOC=RK3588

if defined PLAN goto :plan

echo cpu=!CPU! soc=%SOC% >> "%LOG%"
if not "%SOC%"=="RK3588" (
  dism /English /Image:%IMG% /Add-Driver /Driver:"%DRV%" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
  exit /b 0
)
echo RK3588: leaving out %SKIP3588%, worproject's drivers serve their IDs here.
for /d %%d in ("%DRV%\*") do (
  set SKIPPED=
  for %%s in (%SKIP3588%) do if /i "%%~nxd"=="%%s" set SKIPPED=1
  if defined SKIPPED (
    echo skip %%~nxd >> "%LOG%"
  ) else (
    dism /English /Image:%IMG% /Add-Driver /Driver:"%%~fd" /Recurse /ForceUnsigned >> "%LOG%" 2>&1 || exit /b 1
  )
)
exit /b 0

:plan
for /d %%d in ("%DRV%\*") do (
  set SKIPPED=
  if "%SOC%"=="RK3588" for %%s in (%SKIP3588%) do if /i "%%~nxd"=="%%s" set SKIPPED=1
  if defined SKIPPED (
    echo skip %%~nxd
  ) else (
    echo add %%~nxd
  )
)
echo soc=%SOC%
exit /b 0
