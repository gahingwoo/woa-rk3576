<#
.SYNOPSIS
  Show or set the brightness of the TaishanPi 1M 3.1 inch screen, through
  the gp7101 driver (ACPI\RKCP7101).

.DESCRIPTION
  Without -Percent, prints the current level. With it, sets the level
  (0 to 100; 0 turns the backlight off). The driver keeps the level and
  sets it again at every start. Run as administrator.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File brightness.ps1
  powershell -ExecutionPolicy Bypass -File brightness.ps1 -Percent 40

  Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
  SPDX-License-Identifier: GPL-2.0-only
#>
param(
    [ValidateRange(0, 100)][int]$Percent = -1
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

public static class Gp7101
{
    // ntddvdeo.h: CTL_CODE(FILE_DEVICE_VIDEO, 0x126 / 0x127, METHOD_BUFFERED, FILE_ANY_ACCESS)
    const uint IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS = 0x00230498;
    const uint IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS   = 0x0023049C;
    const byte DISPLAYPOLICY_BOTH = 3;

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    static extern SafeFileHandle CreateFile(string name, uint access, uint share,
        IntPtr sa, uint disposition, uint flags, IntPtr template);

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool DeviceIoControl(SafeFileHandle h, uint code, byte[] inBuf, int inLen,
        byte[] outBuf, int outLen, out int returned, IntPtr overlapped);

    static SafeFileHandle Open()
    {
        // GENERIC_READ | GENERIC_WRITE, share read/write, OPEN_EXISTING
        SafeFileHandle h = CreateFile(@"\\.\GP7101Backlight", 0xC0000000, 3, IntPtr.Zero, 3, 0, IntPtr.Zero);
        if (h.IsInvalid)
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(),
                "cannot open \\\\.\\GP7101Backlight (is gp7101 installed and started? run as administrator)");
        return h;
    }

    public static int Get()
    {
        using (SafeFileHandle h = Open()) {
            byte[] b = new byte[3];
            int n;
            if (!DeviceIoControl(h, IOCTL_VIDEO_QUERY_DISPLAY_BRIGHTNESS, null, 0, b, 3, out n, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            return b[1];
        }
    }

    public static void Set(int percent)
    {
        using (SafeFileHandle h = Open()) {
            byte[] b = new byte[] { DISPLAYPOLICY_BOTH, (byte)percent, (byte)percent };
            int n;
            if (!DeviceIoControl(h, IOCTL_VIDEO_SET_DISPLAY_BRIGHTNESS, b, 3, null, 0, out n, IntPtr.Zero))
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        }
    }
}
'@

if ($Percent -ge 0) {
    [Gp7101]::Set($Percent)
}
"Brightness: {0}%" -f [Gp7101]::Get()
