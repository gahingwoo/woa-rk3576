# install-firmware.ps1 - fetch the Wi-Fi firmware for bcmwlsdio and put it
# where the driver looks for it: the BCM43456 (TaishanPi 3M, default),
# with -Chip 43752 the BCM43752 (ArmSoM CM5 on the CM5-IO), with -Chip 43430
# the BCM43430 (AP6212, TaishanPi 1M).
#
# It also fetches the Bluetooth patchram of the same module for bcm4345bt:
# BCM4345C5.hcd (-Chip 43456), BCM4362A2.hcd (-Chip 43752) or
# BCM43430A1.hcd (-Chip 43430), the files and
# hashes of drivers/bluetooth/bcm4345bt/install-firmware.ps1 (-Source ampak).
# Without it the controller runs its ROM firmware. A TaishanPi 3M installed
# by the driver package (Windows 10, 2026-11-30) had no patchram: a
# Bluetooth LE mouse and keyboard paired and showed "Connected" but gave no
# input. The package runs only this script, so the patchram comes with it.
#
# The Wi-Fi files are Broadcom/Cypress/Synaptics firmware and AMPAK board
# data. None of them is part of this repository or its driver packages. This
# script downloads them on the machine it runs on, from pinned commits, and
# refuses any file whose SHA-256 is not the one written here.
#
#   -Source armbian  (default) all three from armbian/firmware: the AP6256
#                    build Linux loads on the TaishanPi 3M under Armbian
#                    (firmware 7.45.96.0, AMPAK NVRAM "AP6256_NVRAM_V1.1").
#                    Armbian's firmware repository gives no licence for them.
#   -Source rpi      firmware and CLM blob from Raspberry Pi's
#                    firmware-nonfree (7.45.96.252, Synaptics licence:
#                    redistribution in object code, for use with Synaptics
#                    chips), with Armbian's AP6256 NVRAM. Raspberry Pi's own
#                    NVRAM is for the Pi 400's RF layout and is not used.
#   -Dir PATH        use brcmfmac<chip>-sdio.bin/.txt/.clm_blob you already
#                    have (not hash-checked here; the driver checks their form)
#   -WindowsDir W:\Windows
#                    put them into a Windows that is not running (install.cmd
#                    W:\ <board>) instead of this one
#
# Files already in place with the pinned SHA-256 are kept, nothing is
# downloaded for them: a second run (install.cmd, Maskrom Studio's first
# boot) is quick and works offline. It exits 0 when all four (the three
# Wi-Fi files and the patchram) are in place.
#
#   -Chip 43752      the CM5-IO's files, all three from armbian/firmware at
#                    the same commit: AMPAK's AP6275S (BCM43752 rev 2) build,
#                    firmware 18.35.387.23.7 ("4362a2-roml", 2020-07-13),
#                    NVRAM "AP6275S_NVRAM_V1.7_20210726". The CM5's module is
#                    a BW3752-50B1, not an AP6275S: this is the set brcmfmac
#                    ran on the CM5-IO under Fedora, not one tuned for its
#                    RF layout. No licence given. -Source
#                    rpi does not exist for this chip.
#
#   -Chip 43430      the TaishanPi 1M's files, the ones Linux loads there
#                    under Armbian, from armbian/firmware at the same commit:
#                    firmware 7.45.98.118 ("43430a1-roml", Cypress, 2021-03-30)
#                    and its CLM blob, byte for byte linux-firmware's
#                    cypress/cyfmac43430-sdio.bin/.clm_blob (LICENCE.cypress:
#                    redistribution in object code, for use with Cypress
#                    chips); AMPAK's NVRAM "AP6212_NVRAM_V1.0_20140603" (no
#                    licence given; linux-firmware has the same values as
#                    brcmfmac43430-sdio.AP6212.txt under GPL-2.0+, without
#                    the out-of-band wake lines); the Bluetooth patchram is
#                    AMPAK's ap6212/bcm43438a1.hcd ("BCM43438A1 26MHz
#                    AP6212A1_CL1", no licence given), saved as
#                    BCM43430A1.hcd. 2.4 GHz only. -Source rpi does not
#                    exist for this chip.
#
# Run as administrator, then restart Windows:
#   powershell -ExecutionPolicy Bypass -File install-firmware.ps1
#   powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43752
#   powershell -ExecutionPolicy Bypass -File install-firmware.ps1 -Chip 43430
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [ValidateSet('armbian', 'rpi')] [string] $Source = 'armbian',
    [ValidateSet('43456', '43752', '43430')] [string] $Chip = '43456',
    [string] $Dir = '',
    [string] $WindowsDir = ''
)

$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 draws a progress bar per chunk: much slower downloads.
$ProgressPreference = 'SilentlyContinue'

$armbian = 'https://raw.githubusercontent.com/armbian/firmware/db8cc456dad5ad511b04f8a5130acda392cad20b/brcm'
$rpi = 'https://raw.githubusercontent.com/RPi-Distro/firmware-nonfree/b1833f18a816cf8fd73ca86e27f9eecea11bf991/debian/added-firmware/brcm'

$files = @{
    armbian = @(
        @{ Name = 'brcmfmac43456-sdio.bin'; Url = "$armbian/brcmfmac43456-sdio.bin"; Size = 482927
           Sha256 = '3167956A7B2CFFC4CFCAF6A282B95728C529EEBEF18A5D9E6D9FF32DE32CC67C' },
        @{ Name = 'brcmfmac43456-sdio.clm_blob'; Url = "$armbian/brcmfmac43456-sdio.clm_blob"; Size = 7163
           Sha256 = '2DBD7D22FC9AF0EB560CEAB45B19646D211BC7B34A1DD00C6BFAC5DD6BA25E8A' },
        @{ Name = 'brcmfmac43456-sdio.txt'; Url = "$armbian/brcmfmac43456-sdio.txt"; Size = 2099
           Sha256 = '66C71EB53B47C49D42386B66735134578640B0946F3F46E44F384FEF5AACFD9E' }
    )
    rpi = @(
        @{ Name = 'brcmfmac43456-sdio.bin'; Url = "$rpi/brcmfmac43456-sdio.bin"; Size = 593869
           Sha256 = 'DC4429F13B59F8C271E940C28B2A197455A8E02270FCC7A2F9036AA1E4C739FB' },
        @{ Name = 'brcmfmac43456-sdio.clm_blob'; Url = "$rpi/brcmfmac43456-sdio.clm_blob"; Size = 7163
           Sha256 = '2DBD7D22FC9AF0EB560CEAB45B19646D211BC7B34A1DD00C6BFAC5DD6BA25E8A' },
        @{ Name = 'brcmfmac43456-sdio.txt'; Url = "$armbian/brcmfmac43456-sdio.txt"; Size = 2099
           Sha256 = '66C71EB53B47C49D42386B66735134578640B0946F3F46E44F384FEF5AACFD9E' }
    )
    armbian43752 = @(
        @{ Name = 'brcmfmac43752-sdio.bin'; Url = "$armbian/brcmfmac43752-sdio.bin"; Size = 743607
           Sha256 = '46F62076768E50938D0E29B306B24D4663DE20B07B474C4759D5801FCBF0BDDE' },
        @{ Name = 'brcmfmac43752-sdio.clm_blob'; Url = "$armbian/brcmfmac43752-sdio.clm_blob"; Size = 29225
           Sha256 = '5143146E1923F87F7AAB8DF043ABCF89A657FA9FDC3B22A38806399730D9A97A' },
        @{ Name = 'brcmfmac43752-sdio.txt'; Url = "$armbian/brcmfmac43752-sdio.txt"; Size = 8355
           Sha256 = '2D2723101FE9C66C853DDB1E2D715851BA100A4390F8AC72FC84DD35736CC66F' }
    )
    armbian43430 = @(
        @{ Name = 'brcmfmac43430-sdio.bin'; Url = "$armbian/brcmfmac43430-sdio.bin"; Size = 419798
           Sha256 = '93F3C40C94340C29A40714CB04E3E89974870FCAE42A844B8A4544750159F40D' },
        @{ Name = 'brcmfmac43430-sdio.clm_blob'; Url = "$armbian/brcmfmac43430-sdio.clm_blob"; Size = 4733
           Sha256 = '3376B9C9B32D16BF762E21C7FAFB665365070AE240D092498D0D1987C22022AA' },
        @{ Name = 'brcmfmac43430-sdio.txt'; Url = "$armbian/brcmfmac43430-sdio.txt"; Size = 902
           Sha256 = 'F7AB3C146DA63CD41AB3BC3B07B748704B606372B36930652EEF3A1507AE8D99' }
    )
}

# The module's Bluetooth patchram, whatever -Source says for Wi-Fi.
$patchram = @{
    '43456' = @{ Name = 'BCM4345C5.hcd'; Size = 45667
                 Url = 'https://raw.githubusercontent.com/armbian/firmware/6b6f053f6089e08dd2a675cda1ec813de2e842e2/brcm/BCM4345C5.hcd'
                 Sha256 = 'F67164F0EDA8D4CA96305E177A61542BF8B470F2F1C456B66FE8C660650F1C7A' }
    '43752' = @{ Name = 'BCM4362A2.hcd'; Size = 80602
                 Url = 'https://raw.githubusercontent.com/armbian/firmware/db8cc456dad5ad511b04f8a5130acda392cad20b/brcm/BCM4362A2.hcd'
                 Sha256 = '18901A5BEF1D418B6895E92D0AFAE36234F4160B237465DFCA3D75E9844E93EF' }
    # brcm/BCM43430A1.hcd in armbian/firmware is a symbolic link to this file
    '43430' = @{ Name = 'BCM43430A1.hcd'; Size = 33376
                 Url = 'https://raw.githubusercontent.com/armbian/firmware/db8cc456dad5ad511b04f8a5130acda392cad20b/ap6212/bcm43438a1.hcd'
                 Sha256 = 'D396912AA4EFA7E0EA93DC6B63B1088619B59676AB53404D14FE79F5C71A5DA0' }
}

if ($Chip -eq '43752' -or $Chip -eq '43430') {
    if ($Source -ne 'armbian') { throw "-Source $Source has no files for the BCM$Chip; use armbian" }
    $set = "armbian$Chip"
} else {
    $set = $Source
}
$want = @($files[$set]) + $patchram[$Chip]

# An x86 PowerShell (what Windows 10 on Arm starts by default, over SSH
# too) sees System32 redirected to SysWOW64: the files would land where the
# ARM64 driver never looks (bcmwlwdi on the CM5-IO, 2026-11-29: open failed
# 0xC000003A). Sysnative is the real System32 for a 32-bit process.
$sys32 = Join-Path $env:SystemRoot 'System32'
if ($WindowsDir -ne '') {
    # Another Windows: no redirection applies to its System32.
    $sys32 = Join-Path $WindowsDir 'System32'
    if (-not (Test-Path -LiteralPath (Join-Path $sys32 'config\SYSTEM'))) { throw "no Windows at $WindowsDir" }
} elseif (-not [Environment]::Is64BitProcess) {
    $native = Join-Path $env:SystemRoot 'Sysnative'
    if (Test-Path -LiteralPath $native) { $sys32 = $native }
}
$destDir = Join-Path $sys32 'drivers\brcm'
New-Item -ItemType Directory -Force -Path $destDir | Out-Null

if ($Dir -ne '') {
    foreach ($n in "brcmfmac$Chip-sdio.bin", "brcmfmac$Chip-sdio.clm_blob", "brcmfmac$Chip-sdio.txt") {
        $src = Join-Path $Dir $n
        if (-not (Test-Path -LiteralPath $src)) { throw "missing $src" }
        Copy-Item -LiteralPath $src -Destination (Join-Path $destDir $n) -Force
        Write-Host "Installed $n from $Dir"
    }
    $bt = $patchram[$Chip].Name
    if (Test-Path -LiteralPath (Join-Path $Dir $bt)) {
        Copy-Item -LiteralPath (Join-Path $Dir $bt) -Destination (Join-Path $destDir $bt) -Force
        Write-Host "Installed $bt from $Dir"
    }
} else {
    $need = @()
    foreach ($f in $want) {
        $have = Join-Path $destDir $f.Name
        if ((Test-Path -LiteralPath $have) -and (Get-Item -LiteralPath $have).Length -eq $f.Size -and
            (Get-FileHash -Algorithm SHA256 -LiteralPath $have).Hash -eq $f.Sha256) {
            Write-Host "$($f.Name) is already in place (SHA-256 ok)"
        } else {
            $need += $f
        }
    }
    if (-not $need) {
        Write-Host "The BCM$Chip Wi-Fi firmware and Bluetooth patchram are installed in $destDir."
        exit 0
    }
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    foreach ($f in $need) {
        $tmp = Join-Path $env:TEMP "$($f.Name).download"
        Write-Host "Downloading $($f.Url)"
        Invoke-WebRequest -UseBasicParsing -Uri $f.Url -OutFile $tmp
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $tmp).Hash
        $size = (Get-Item -LiteralPath $tmp).Length
        if ($hash -ne $f.Sha256 -or $size -ne $f.Size) {
            Remove-Item -LiteralPath $tmp -Force
            throw "$($f.Name) does not match: SHA-256 $hash, $size bytes"
        }
        Move-Item -LiteralPath $tmp -Destination (Join-Path $destDir $f.Name) -Force
        Write-Host "Installed $($f.Name) (SHA-256 ok)"
    }
}

# The driver reads the files when it starts. Restart Windows rather than
# disabling and enabling the device: a second start on a chip that is
# already running firmware has not been tried on the board.
Write-Host 'Done. Restart Windows for the Wi-Fi and Bluetooth drivers to load the files.'
