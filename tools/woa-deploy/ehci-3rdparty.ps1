<#
ehci-3rdparty.ps1 - TaishanPi 1M (RK3566) only: put worproject's
usbehci_nointerlocked driver onto a WinPE stick, so its USB 2.0 Type-A port
works in WinPE and in the Windows deploy-windows.cmd installs.

This repository does not ship that driver: it is a modified Microsoft
binary. This script downloads it from worproject's GitHub release, checks its
SHA-256, copies it to <stick>\woa-drivers-3rdparty\usbehci_nointerlocked, and
adds it to <stick>\sources\boot.wim with DISM /Add-Driver (plus a copy under
X:\woa-boot\usbehci). It then checks that boot.wim's usbehci service points
at usbehci_nointerlocked.sys and sets it if not: usbehci is preloaded on a USB
boot, so without that WinPE started from this port cannot see its own stick.

Usage, from an elevated PowerShell:
  powershell -ExecutionPolicy Bypass -File ehci-3rdparty.ps1 -Stick E: [-Yes]
Linux: ehci-3rdparty.sh.
#>
param(
  [Parameter(Mandatory = $true)][string]$Stick,
  [switch]$Yes
)
$ErrorActionPreference = 'Stop'
$Url    = 'https://github.com/worproject/Rockchip-Windows-Drivers/releases/download/v0.2/RkDrvPkg_ARM64_Release_v0.2_testsigned.zip'
$Sha256 = 'd95086a594b430de493727b4a18eb39312f5181e417c7f0e6f119a9baad35fc2'
$Pkg    = 'usbehci_nointerlocked'

$Stick = $Stick.TrimEnd('\')
$wim = Join-Path $Stick 'sources\boot.wim'
if (-not (Test-Path $wim)) { throw "$wim not found" }
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
           [Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $admin) { throw 'run this from an elevated PowerShell (DISM needs it)' }

Write-Host @"
This downloads a third-party driver that woa-rk3576 does not ship:
  what:  usbehci_nointerlocked (Microsoft's usbehci, patched by worproject)
  from:  $Url
  why:   the TaishanPi 1M USB 2.0 Type-A port crashes Windows 11 22H2/23H2
         with the inbox driver; Windows 11 24H2 and later do not need it.
It is test-signed, like the rest of this stick.
"@
if (-not $Yes) {
  $a = Read-Host 'Download and add it? [y/N]'
  if ($a -notmatch '^[yY]$') { Write-Host 'Skipped. Nothing was changed.'; exit 0 }
}

$w = Join-Path $env:TEMP ("woa-ehci-" + [guid]::NewGuid().ToString('N'))
$mnt = Join-Path $w 'mount'
New-Item -ItemType Directory -Force -Path $mnt | Out-Null
$mounted = $false
try {
  $zip = Join-Path $w 'pkg.zip'
  [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
  Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $zip
  if ((Get-FileHash -Algorithm SHA256 $zip).Hash -ne $Sha256) { throw 'SHA-256 mismatch; not using it' }
  Expand-Archive -Path $zip -DestinationPath (Join-Path $w 'x')
  $src = Join-Path $w "x\$Pkg"
  foreach ($f in "$Pkg.inf", "$Pkg.sys", "$Pkg.cat") {
    if (-not (Test-Path (Join-Path $src $f))) { throw "$f not in the zip" }
  }

  $dst = Join-Path $Stick "woa-drivers-3rdparty\$Pkg"
  if (Test-Path $dst) { Remove-Item $dst -Recurse -Force }
  New-Item -ItemType Directory -Force -Path $dst | Out-Null
  Copy-Item "$src\*" $dst -Force

  dism /English /Mount-Image /ImageFile:"$wim" /Index:1 /MountDir:"$mnt"
  if ($LASTEXITCODE) { throw "DISM mount failed: $LASTEXITCODE" }
  $mounted = $true
  dism /English /Image:"$mnt" /Add-Driver /Driver:"$src\$Pkg.inf" /ForceUnsigned
  if ($LASTEXITCODE) { throw "DISM Add-Driver failed: $LASTEXITCODE" }
  New-Item -ItemType Directory -Force -Path "$mnt\woa-boot\usbehci" | Out-Null
  Copy-Item "$src\*" "$mnt\woa-boot\usbehci" -Force

  # usbehci has BootFlags 4 and loads before PnP can pick a driver; it must
  # already be the patched binary.
  $sys = "$mnt\Windows\System32\drivers\$Pkg.sys"
  if (-not (Test-Path $sys)) { Copy-Item "$src\$Pkg.sys" $sys -Force }
  reg load HKLM\WOAPE "$mnt\Windows\System32\config\SYSTEM" | Out-Null
  if ($LASTEXITCODE) { throw 'reg load failed' }
  try {
    $key = 'HKLM:\WOAPE\ControlSet001\Services\usbehci'
    $ip = (Get-ItemProperty $key -Name ImagePath -ErrorAction SilentlyContinue).ImagePath
    Write-Host "usbehci ImagePath after DISM: $ip"
    if ($ip -notmatch "\\$Pkg\.sys$") {
      reg add HKLM\WOAPE\ControlSet001\Services\usbehci /v ImagePath /t REG_EXPAND_SZ `
        /d "\SystemRoot\System32\drivers\$Pkg.sys" /f | Out-Null
      if ($LASTEXITCODE) { throw 'setting ImagePath failed' }
      Write-Host "usbehci ImagePath set to \SystemRoot\System32\drivers\$Pkg.sys"
    }
  } finally {
    [GC]::Collect()
    reg unload HKLM\WOAPE | Out-Null
  }

  dism /English /Unmount-Image /MountDir:"$mnt" /Commit
  if ($LASTEXITCODE) { throw "DISM unmount failed: $LASTEXITCODE" }
  $mounted = $false
  Write-Host "Done: $dst and sources\boot.wim updated."
} finally {
  if ($mounted) { dism /English /Unmount-Image /MountDir:"$mnt" /Discard | Out-Null }
  Remove-Item $w -Recurse -Force -ErrorAction SilentlyContinue
}
