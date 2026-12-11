@echo off
rem ---------------------------------------------------------------------------
rem startnet.cmd - baked into boot.wim by .github/workflows/winpe.yml.
rem
rem WinPE runs this instead of a logon. wpeinit brings up PnP and networking;
rem after that we look for the collector on the media we booted from and run it
rem there, so its output lands on the USB stick and can be read from Linux.
rem
rem X: is the RAM disk and does not survive a reboot, which is why the output
rem must go to a real volume. The stick is found by looking for the collector
rem itself rather than by drive letter: WinPE assigns letters in an order that
rem depends on what enumerated, and on this board that order has changed
rem between boots.
rem
rem RK3566 (TaishanPi 1M, told by its eMMC HID RKCP6D40): the USB 2.0 Type-A
rem port is EHCI with _HID RKCP0D20, which only worproject's
rem usbehci_nointerlocked drives on 22621/22631. We do not ship that driver;
rem docs/INSTALL.md says how to put it on the stick. When it is there, it is
rem loaded here and the stick is waited for, because it only appears once the
rem port has a driver. Other boards skip all of this.
rem ---------------------------------------------------------------------------
wpeinit

set EHCI=
reg query HKLM\SYSTEM\CurrentControlSet\Enum\ACPI\RKCP6D40 >nul 2>&1 || goto :find
if exist "X:\woa-boot\usbehci\usbehci_nointerlocked.inf" set EHCI=X:\woa-boot\usbehci
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
    if not defined EHCI if exist "%%d:\woa-drivers-3rdparty\usbehci_nointerlocked\usbehci_nointerlocked.inf" set EHCI=%%d:\woa-drivers-3rdparty\usbehci_nointerlocked
)
if not defined EHCI (
    echo RK3566: no usbehci_nointerlocked package found; the USB 2.0 Type-A port
    echo stays without a driver. See docs/INSTALL.md.
    goto :find
)
echo Loading %EHCI%\usbehci_nointerlocked.inf
drvload "%EHCI%\usbehci_nointerlocked.inf"

:find
set TRIES=0
:again
for %%d in (C D E F G H I J K L M N O P Q R S T U V W Y Z) do (
    if exist "%%d:\woa-debug\collect.cmd" (
        echo Running %%d:\woa-debug\collect.cmd
        call "%%d:\woa-debug\collect.cmd" %%d:
        echo.
        echo Output is in %%d:\woa-debug\out\
        if exist "%%d:\woa-deploy\deploy-windows.cmd" (
            echo.
            echo To install Windows onto the eMMC, run:
            echo     %%d:\woa-deploy\deploy-windows.cmd
        )
        goto :done
    )
)
rem Only after loading the EHCI driver is there anything to wait for: about
rem 40 s, 20 rounds of a 2 s ping.
if defined EHCI if %TRIES% LSS 20 (
    set /a TRIES+=1
    ping -n 3 127.0.0.1 >nul
    goto :again
)
echo No woa-debug\collect.cmd found on any volume - skipping collection.

:done
