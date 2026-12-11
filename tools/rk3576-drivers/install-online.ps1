# install-online.ps1 - install.cmd /online: put the driver package for one
# board into this running Windows without starting any of it.
#
#   install-online.ps1 -Board tspi3m|cm5io|rock4d|tspi1m [-Optional] [-Plan]
#
# 1. Trusts certs\*.cer (Root and TrustedPublisher).
# 2. Stages every driver of boards\<board>.txt (and <board>-optional.txt with
#    -Optional): pnputil /add-driver, never /install. Nothing is loaded now.
# 3. Finds the present devices each staged INF matches (hardware or
#    compatible ID) and marks for reinstall (ConfigFlags |= 0x20,
#    CONFIGFLAG_REINSTALL) the ones with no driver or an older one than the
#    package's DriverVer. The marking runs as SYSTEM, the only account that
#    may write the Enum keys, through a one-shot scheduled task running
#    mark-reinstall.ps1. At the next boot PnP installs them from the store.
#    Never marked: the SD/eMMC hosts (dwcsdhc, dwcmshc), which the running
#    Windows may be booted from, and the Ethernet adapter (dwc_eqos, on
#    Windows 10 dwc_eqos10) unless it has no driver at all. Their packages are staged only.
#    Devices that are not present now (a stored instance in the Enum key,
#    for example the SDIO host while the firmware's SDIO Wi-Fi is off) are
#    matched and marked the same way: a device that comes back keeps its
#    old driver binding, PnP does not choose again unless it is marked.
# 3b. The storage hosts' services (dwcsdhc, dwcmshc): their devices are
#    never marked, so after an online update the service's ImagePath still
#    named the OLD package's .sys in the DriverStore, and every device of
#    that service went on loading it. dwcmshc is one service for two
#    devices, the SD slot and the SDIO host: 2026-11-30, CM5-IO, the SDIO
#    host was reinstalled later, PnP stopped and restarted both controllers
#    on the old 11/25 image and the board died with DPC_WATCHDOG_VIOLATION.
#    So the service's ImagePath is pointed at the .sys of the package just
#    staged (its DriverStore\FileRepository folder, found by the .sys's
#    SHA-256), written as SYSTEM by mark-reinstall.ps1. At the next boot
#    every device of the service loads the new image; nothing is
#    reinstalled and nothing changes before the restart. Only when the
#    image is all that changes: the current ImagePath must be in a package
#    of the same INF, older than this one, and the two INFs must be the
#    same apart from DriverVer (same registry settings, same IDs, same
#    service). Otherwise it is left alone and says why (an offline
#    install, install.cmd W:\ from WinPE, updates it). The log says how to
#    put the old ImagePath back from WinPE.
#    On Windows 10 the same task also removes stornvme.inf from the
#    DriverDatabase entry for PCI\CC_010802 when rk3xnvme is in the list,
#    so the NVMe controller takes rk3xnvme (see rk3xnvme's README).
# 3a. Wi-Fi (bcmwlwdi on Windows 10, bcmwlwifi on Windows 11)
#    or Bluetooth (bcm4345bt) in the list: runs install-firmware.ps1
#    -Chip 43456 (TaishanPi 3M), 43752 (CM5-IO) or 43430 (TaishanPi 1M)
#    in a native PowerShell,
#    once. It fetches the Wi-Fi files and the Bluetooth patchram.
#    The firmware is not redistributable, so it is not in the package: the
#    script downloads it from pinned commits, checks its SHA-256 and keeps
#    files already in place. Without a network it says how to run it later;
#    the drivers are staged anyway.
# 4. Sets up the follow-up check: %ProgramData%\RK3576\drivers gets
#    expected.json (each marked device and the package DriverVer it should
#    be on after the restart, and each staged INF with its IDs and
#    DriverVer, so the check also finds a device that comes back under
#    another instance ID), verify-bound.ps1 and mark-reinstall.ps1, and
#    the SYSTEM task rk3576-drivers-verify runs verify-bound.ps1 at each boot
#    until it removes itself. A device still on its old driver is marked
#    again, once (2026-11-27: PnP selected the new maliwddm and never
#    configured it). See verify-bound.ps1.
# 4a. Audio (csaudiork3x or rk3xi2sbus in the list): a package from before
#    rk3xi2sbus named each SAI's audio child after its MMIO base left the
#    old CSAUDIO\RK&CLTR instances behind as non-present devices, and
#    Windows numbered the new endpoints after them ("Microphone (4- Rockchip
#    I2S Audio (WDM))"). The new instances only exist after the restart, so
#    the boot check removes the old ones and their non-present endpoints
#    and renumbers the endpoint names (verify-bound.ps1 step 2b). This step
#    says which instances are old (non-present with a present one on the
#    same SAI, or present under an old-style ID) and sets the follow-up
#    check up for them, also when no device is marked (install.cmd W:\
#    from WinPE, then install.cmd /online after the first boot).
# 5. Asks for a restart. Nothing else is changed.
#
# -Plan does step 3's matching, prints what would be marked and which
# service images would be pointed where, and changes nothing (no certutil,
# pnputil, registry write or scheduled task). CI runs it.
# With -Plan only, for tests: -FakeDevices F.json takes the devices from F
# instead of this Windows ([{"Id", "Name", "Ids": [...], "Present": true or
# false (default true), "Parent" (audio devices and endpoints, step 4a),
# "Driver": null or {"Inf", "Date", "Version"}}]),
# -FakeServices F.json the services' ImagePath ({"<service>": "<path>"}),
# -FakeStore DIR a folder standing in for DriverStore\FileRepository, and
# -ExpectedOut F writes the expected.json step 4 would write.
# Log: install-online.log in a new %SystemRoot%\Temp\rk3576-drivers-<id>
# folder (made here, so only administrators can write to it: the SYSTEM
# task runs the copy of mark-reinstall.ps1 in it).
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [Parameter(Mandatory = $true)][string]$Board,
    [switch]$Optional,
    [switch]$Plan,
    [string]$FakeDevices,
    [string]$ExpectedOut,
    [string]$FakeServices,
    [string]$FakeStore,
    # The Windows build to pick the drivers for; 0 (the default) is this
    # Windows'. For -Plan runs of another build.
    [int]$Build = 0
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
# Windows 10 on Arm has only an x86 Windows PowerShell, and in an x86
# process System32 is SysWOW64, which has no pnputil.exe: the first
# /add-driver failed with "The term 'pnputil' is not recognized" and nothing
# was staged (CM5-IO, Windows 10 19045, 0.6.0). Sysnative is the real
# System32 there; the system tools are called through it.
$Sys = Join-Path $env:SystemRoot 'System32'
if (-not [Environment]::Is64BitProcess) {
    $n = Join-Path $env:SystemRoot 'Sysnative'
    if (Test-Path -LiteralPath $n) { $Sys = $n }
}
function Native([string]$exe) { return (Join-Path $Sys $exe) }
$work = Join-Path $env:SystemRoot ('Temp\rk3576-drivers-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
$state = Join-Path $env:ProgramData 'RK3576\drivers'
$VerifyTask = 'rk3576-drivers-verify'
$log = @()
function Say([string]$t) { $script:log += $t; Write-Host $t }

# Drivers whose devices are never marked, and why.
$NeverMark = @{
    'dwcsdhc' = 'eMMC host: Windows may be running from it; staged only, its service image is updated instead (below)'
    'dwcmshc' = 'SD/SDIO host: Windows may be running from it; staged only, its service image is updated instead (below)'
}
# Windows 10 only: inbox INFs to take out of the DriverDatabase for an ID,
# so the package's driver is the only one Plug and Play finds for it. An
# inbox driver outranks a test-signed one whatever the ID (rk3xnvme README).
$UnmapOnWin10 = @{
    'rk3xnvme' = 'PCI\CC_010802 stornvme.inf'
}
# Drivers that need firmware this package cannot carry: the chip
# install-firmware.ps1 fetches the files for, per board (the Wi-Fi files
# and the Bluetooth patchram of that module).
$WifiFirmware = @{
    'bcmwlwdi' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752'; 'tspi1m' = '43430' }
    'bcm4345bt' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752'; 'tspi1m' = '43430' }
    'bcmwlwifi' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752'; 'tspi1m' = '43430' }
}
$MarkOnlyIfNoDriver = @{
    'dwc_eqos' = 'network adapter with a driver: staged only, so a remote session keeps its connection'
    'dwc_eqos10' = 'network adapter with a driver: staged only, so a remote session keeps its connection'
}

# One INF line without its comment (a ';' outside double quotes), trimmed.
function Remove-InfComment([string]$raw) {
    $l = ''
    $q = $false
    foreach ($c in $raw.ToCharArray()) {
        if ($c -eq '"') { $q = -not $q }
        elseif ($c -eq ';' -and -not $q) { break }
        $l += $c
    }
    $l.Trim()
}

# The parts of an INF this needs: DriverVer, the IDs of its models sections
# and the services it adds (name and binary file name).
function Read-Inf([string]$path) {
    $sec = @{}
    $cur = $null
    foreach ($raw in Get-Content -LiteralPath $path) {
        $l = Remove-InfComment $raw
        if (-not $l) { continue }
        if ($l -match '^\[(.+)\]$') {
            $cur = $Matches[1].Trim().ToLowerInvariant()
            if (-not $sec.ContainsKey($cur)) { $sec[$cur] = New-Object System.Collections.ArrayList }
            continue
        }
        if ($cur) { [void]$sec[$cur].Add($l) }
    }
    $ver = $null; $date = $null
    foreach ($l in @($sec['version'])) {
        if ($l -match '^DriverVer\s*=\s*(\d{1,2})/(\d{1,2})/(\d{4})\s*(,\s*([\d.]+))?') {
            $date = New-Object DateTime ([int]$Matches[3]), ([int]$Matches[1]), ([int]$Matches[2])
            $v = if ($Matches[5]) { $Matches[5] } else { '0.0.0.0' }
            while (($v -split '\.').Count -lt 4) { $v += '.0' }
            $ver = [version]$v
        }
    }
    $ids = New-Object System.Collections.ArrayList
    foreach ($m in @($sec['manufacturer'])) {
        if ($m -notmatch '=') { continue }
        $f = @(($m -split '=', 2)[1] -split ',' | ForEach-Object { $_.Trim() })
        $models = @($f[0])
        foreach ($dec in $f[1..($f.Count)]) { if ($dec) { $models += "$($f[0]).$dec" } }
        foreach ($ms in $models) {
            foreach ($l in @($sec[$ms.ToLowerInvariant()])) {
                if ($l -notmatch '=') { continue }
                $parts = @(($l -split '=', 2)[1] -split ',' | ForEach-Object { $_.Trim() })
                foreach ($id in $parts[1..($parts.Count)]) {
                    if ($id -and -not $ids.Contains($id.ToUpperInvariant())) { [void]$ids.Add($id.ToUpperInvariant()) }
                }
            }
        }
    }
    $str = @{}
    foreach ($l in @($sec['strings'])) {
        if ($l -match '^([^=]+?)\s*=\s*"?(.*?)"?$') { $str[$Matches[1].Trim().ToLowerInvariant()] = $Matches[2] }
    }
    $svcs = @()
    foreach ($k in @($sec.Keys)) {
        foreach ($l in @($sec[$k])) {
            if ($l -notmatch '^AddService\s*=\s*(.+)$') { continue }
            $f = @($Matches[1] -split ',' | ForEach-Object { $_.Trim().Trim('"') })
            if ($f.Count -lt 3 -or -not $f[0]) { continue }
            $n = $f[0]
            if ($n -match '^%(.+)%$' -and $str.ContainsKey($Matches[1].ToLowerInvariant())) { $n = $str[$Matches[1].ToLowerInvariant()] }
            $bin = $null
            foreach ($b in @($sec[$f[2].ToLowerInvariant()])) {
                if ($b -match '^ServiceBinary\s*=\s*(.+)$') { $bin = ($Matches[1].Trim().Trim('"') -split '\\')[-1] }
            }
            if ($bin -and -not ($svcs | Where-Object { $_.Name -eq $n })) { $svcs += [pscustomobject]@{ Name = $n; Binary = $bin } }
        }
    }
    [pscustomobject]@{ Path = $path; Date = $date; Version = $ver; Ids = @($ids); Services = @($svcs) }
}

# An INF's lines without comments, blanks, spacing and its DriverVer: two
# packages with the same body differ in nothing but the binary they carry.
function Get-InfBody([string]$path) {
    @(Get-Content -LiteralPath $path | ForEach-Object { ((Remove-InfComment $_) -replace '\s+', ' ' -replace ' ?([=,]) ?', '$1').Trim() } |
        Where-Object { $_ -and $_ -notmatch '^DriverVer=' })
}
# $null when the two INFs have the same body, else the first difference.
function Compare-InfBody([string]$a, [string]$b) {
    $x = @(Get-InfBody $a); $y = @(Get-InfBody $b)
    for ($n = 0; $n -lt [Math]::Max($x.Count, $y.Count); $n++) {
        $l = if ($n -lt $x.Count) { $x[$n] } else { '' }
        $r = if ($n -lt $y.Count) { $y[$n] } else { '' }
        if ($l -ne $r) { return "'$l' against '$r'" }
    }
    return $null
}

# A service's ImagePath as stored (not expanded), $null without the service.
# The 64-bit view: Windows 10 on Arm runs this in an x86 PowerShell.
function Get-ServiceImage([string]$name) {
    if ($FakeServices) {
        $p = $script:fakeSvc.PSObject.Properties[$name]
        if ($p) { return [string]$p.Value }
        return $null
    }
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    $k = $base.OpenSubKey("SYSTEM\CurrentControlSet\Services\$name")
    if (-not $k) { $base.Close(); return $null }
    try { return $k.GetValue('ImagePath', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames) }
    finally { $k.Close(); $base.Close() }
}

# The file an ImagePath names, as this process can open it (System32
# through $Sys: Sysnative from an x86 PowerShell).
function Resolve-ImageFile([string]$image) {
    $p = $image.Trim('"')
    if ($p.StartsWith('\??\')) { $p = $p.Substring(4) }
    $p = $p -replace '^\\SystemRoot\\', '' -replace '^%SystemRoot%\\', ''
    if ($p -match '^System32\\(.*)$') { return (Join-Path $Sys $Matches[1]) }
    if ($p -notmatch '^[A-Za-z]:\\|^\\\\') { return (Join-Path $env:SystemRoot $p) }
    $p
}

# The DriverStore copy of a package binary: the FileRepository folder
# <inf name>_* holding a file of that name with the same SHA-256. Returns
# the folder, the file and the ImagePath that names it.
function Find-StagedCopy([string]$store, [string]$infName, [string]$sys) {
    $leaf = Split-Path $sys -Leaf
    $h = (Get-FileHash -LiteralPath $sys -Algorithm SHA256).Hash
    foreach ($dir in @(Get-ChildItem -LiteralPath $store -Directory -Filter "${infName}_*" -ErrorAction SilentlyContinue)) {
        $f = Join-Path $dir.FullName $leaf
        if ((Test-Path -LiteralPath $f) -and (Get-FileHash -LiteralPath $f -Algorithm SHA256).Hash -eq $h) {
            $img = if ($FakeStore) { $f } else { "\SystemRoot\System32\DriverStore\FileRepository\$($dir.Name)\$leaf" }
            return [pscustomobject]@{ Dir = $dir.FullName; File = $f; ImagePath = $img }
        }
    }
    return $null
}

# Runs mark-reinstall.ps1 in $dir as SYSTEM (a one-shot task: only SYSTEM
# may write the Enum keys) and returns its log lines, $null if it did not run.
function Invoke-MarkTask([string]$dir) {
    $mlog = Join-Path $dir 'mark-reinstall.log'
    Remove-Item -LiteralPath $mlog -ErrorAction SilentlyContinue
    $task = 'rk3576-drivers-mark'
    $tr = "powershell -NoProfile -ExecutionPolicy Bypass -File $dir\mark-reinstall.ps1"
    & (Native 'schtasks.exe') /create /tn $task /ru SYSTEM /sc once /st 00:00 /f /tr $tr | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "schtasks /create failed (exit $LASTEXITCODE)" }
    & (Native 'schtasks.exe') /run /tn $task | Out-Null
    for ($n = 0; $n -lt 90 -and -not (Test-Path -LiteralPath $mlog); $n++) { Start-Sleep -Seconds 1 }
    & (Native 'schtasks.exe') /delete /tn $task /f | Out-Null
    if (-not (Test-Path -LiteralPath $mlog)) { return $null }
    @(Get-Content -LiteralPath $mlog)
}

$fake = @{}
$fakeSvc = $null
if ($FakeDevices -or $ExpectedOut -or $FakeServices -or $FakeStore) {
    if (-not $Plan) { Write-Host '-FakeDevices, -FakeServices, -FakeStore and -ExpectedOut go with -Plan only.'; exit 2 }
}
if ($FakeDevices) {
    # Windows PowerShell 5.1 passes a JSON array down the pipeline as one object.
    $arr = Get-Content -LiteralPath $FakeDevices -Raw | ConvertFrom-Json
    foreach ($f in $arr) { $fake[$f.Id] = $f }
}
if ($FakeServices) { $fakeSvc = Get-Content -LiteralPath $FakeServices -Raw | ConvertFrom-Json }

function Get-DriverOf([string]$instance) {
    if ($FakeDevices) {
        $f = $fake[$instance].Driver
        if (-not $f) { return $null }
        return [pscustomobject]@{ Inf = $f.Inf; Date = ([DateTime]$f.Date).Date; Version = [version]$f.Version }
    }
    $keys = 'DEVPKEY_Device_DriverInfPath', 'DEVPKEY_Device_DriverDate', 'DEVPKEY_Device_DriverVersion'
    $p = @{}
    foreach ($x in Get-PnpDeviceProperty -InstanceId $instance -KeyName $keys -ErrorAction SilentlyContinue) {
        $p[$x.KeyName] = $x.Data
    }
    $inf = $p['DEVPKEY_Device_DriverInfPath']
    if (-not $inf) { return $null }
    $ver = $null
    try { $ver = [version]$p['DEVPKEY_Device_DriverVersion'] } catch { $ver = [version]'0.0.0.0' }
    $date = $null
    if ($p['DEVPKEY_Device_DriverDate']) { $date = ([DateTime]$p['DEVPKEY_Device_DriverDate']).Date }
    [pscustomobject]@{ Inf = $inf; Date = $date; Version = $ver }
}

# PnP's own order between two packages for one device: the later date wins,
# then the higher version.
function Test-Newer($pkg, $cur) {
    if (-not $pkg.Date) { return $false }
    if (-not $cur.Date) { return $true }
    if ($pkg.Date -ne $cur.Date) { return $pkg.Date -gt $cur.Date }
    return $pkg.Version -gt $cur.Version
}

if (-not (Test-Path -LiteralPath (Join-Path $here "boards\$Board.txt"))) { Write-Host "There is no board $Board in this package (boards\$Board.txt)."; exit 2 }
# The target's build picks the drivers: boards\<board>-builds.txt (and
# -builds-optional.txt) give each driver the builds it is for (drivers.tsv's
# os column), boards\skipped.txt the builds a driver has nothing for yet.
# A package from before those files has the -win10 lists instead.
$build = $Build
if ($build -le 0) {
    try { $build = [int](Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' -ErrorAction Stop).CurrentBuildNumber } catch { $build = 0 }
}
if ($build -le 0) { $build = 22000 }
$osk = if ($build -lt 22000) { '-win10' } else { '' }
$dirs = @()
$skippedMsgs = @()
$byBuild = Join-Path $here "boards\$Board-builds.txt"
if (Test-Path -LiteralPath $byBuild) {
    $lists = @($byBuild)
    if ($Optional) { $lists += Join-Path $here "boards\$Board-builds-optional.txt" }
    foreach ($f in $lists) {
        if (-not (Test-Path -LiteralPath $f)) { continue }
        foreach ($l in Get-Content -LiteralPath $f) {
            $c = $l.Trim() -split "`t"
            if ($c.Count -ge 3 -and -not $c[0].StartsWith('#') -and $build -ge [int]$c[1] -and $build -le [int]$c[2]) { $dirs += $c[0] }
        }
    }
    $sk = Join-Path $here 'boards\skipped.txt'
    if (Test-Path -LiteralPath $sk) {
        foreach ($l in Get-Content -LiteralPath $sk) {
            $c = $l -split "`t", 5
            if ($c.Count -eq 5 -and $build -ge [int]$c[1] -and $build -le [int]$c[2] -and ($c[3] -split ',') -contains $Board) {
                $skippedMsgs += "Skipped $($c[0]) ($($c[4])): it has no driver for build $build yet."
            }
        }
    }
} else {
    if (-not (Test-Path -LiteralPath (Join-Path $here "boards\$Board$osk.txt"))) { $osk = '' }
    $lists = @(Join-Path $here "boards\$Board$osk.txt")
    if ($Optional) { $lists += Join-Path $here "boards\$Board$osk-optional.txt" }
    foreach ($f in $lists) {
        if (Test-Path -LiteralPath $f) {
            $dirs += @(Get-Content -LiteralPath $f | ForEach-Object { $_.Trim() } | Where-Object { $_ -and -not $_.StartsWith('#') })
        }
    }
}
$verFile = Join-Path $here 'VERSION.txt'
$pkgVer = if (Test-Path -LiteralPath $verFile) { (Get-Content -LiteralPath $verFile -TotalCount 1).Trim() } else { 'unknown' }
Say "RK3576 driver package $pkgVer, board $Board$(if ($Plan) { ', plan only (nothing is changed)' })."
Say "Windows build $build$(if ($osk) { ': the Windows 10 drivers' } else { ': the Windows 11 drivers' })."
foreach ($m in $skippedMsgs) { Say $m }

$failed = 0
if (-not $Plan) {
    # pnputil refuses a catalog signed "in the future"; a board without an
    # RTC battery may boot with a clock behind. Best effort.
    & (Native 'w32tm.exe') /resync /force | Out-Null
    foreach ($c in Get-ChildItem (Join-Path $here 'certs') -Filter *.cer) {
        foreach ($store in 'Root', 'TrustedPublisher') {
            & (Native 'certutil.exe') -f -addstore $store $c.FullName | Out-Null
            if ($LASTEXITCODE -ne 0) { Say "Could not trust $($c.Name) ($store, exit $LASTEXITCODE)."; $failed++ }
        }
    }
}

Say 'Devices (present, and the ones Windows knows that are not present now)...'
if ($FakeDevices) {
    $devices = @($fake.Values | ForEach-Object {
        $pr = $true
        if ($_.PSObject.Properties['Present'] -and $_.Present -eq $false) { $pr = $false }
        $par = if ($_.PSObject.Properties['Parent']) { "$($_.Parent)" } else { '' }
        [pscustomobject]@{ Id = $_.Id; Name = $_.Name; Ids = @($_.Ids | ForEach-Object { $_.ToUpperInvariant() }); Present = $pr; Parent = $par }
    })
} else {
    # Without -PresentOnly: every instance under Enum, present or not.
    $devices = @(Get-PnpDevice -ErrorAction SilentlyContinue | ForEach-Object {
        $ids = @($_.HardwareID) + @($_.CompatibleID) | Where-Object { $_ } | ForEach-Object { $_.ToUpperInvariant() }
        $par = ''
        if ($_.InstanceId -like 'CSAUDIO\RK&CLTR\*' -or $_.InstanceId -like 'SWD\MMDEVAPI\*') {
            $par = "$((Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_Parent -ErrorAction SilentlyContinue).Data)"
        }
        [pscustomobject]@{ Id = $_.InstanceId; Name = $_.FriendlyName; Ids = @($ids); Present = [bool]$_.Present; Parent = $par }
    })
}
Say "  $(@($devices | Where-Object { $_.Present }).Count) present, $(@($devices | Where-Object { -not $_.Present }).Count) not present."

$mark = New-Object System.Collections.ArrayList
# Per marked device, the package INF it should be on after the restart.
# Two INFs of the package matching one device: the older of the two, since
# PnP may rank the other one's match lower.
$expect = @{}
# Every staged INF but the never-marked ones, with its IDs, for
# verify-bound.ps1: a device can come back under an instance ID it did not
# have here (2026-11-29, CM5-IO: the two SAI audio devices swapped IDs at
# the restart and one stayed on the old csaudiork3x).
$matchInfs = New-Object System.Collections.ArrayList
# The marked devices that are not present now.
$absent = @{}
# Step 3b: the services of the never-marked packages, to point at the new image.
$images = @()
foreach ($d in $dirs) {
    $infs = @(Get-ChildItem (Join-Path $here "drivers\$d") -Filter *.inf -ErrorAction SilentlyContinue)
    if (-not $infs) { Say "${d}: no INF in drivers\$d."; $failed++; continue }
    foreach ($i in $infs) {
        if (-not $Plan) {
            $o = & (Native 'pnputil.exe') /add-driver $i.FullName
            $rc = $LASTEXITCODE
            if ($rc -ne 0 -and $rc -ne 3010) {
                Say "${d}: pnputil /add-driver $($i.Name) failed (exit $rc)."
                $o | ForEach-Object { Say "    $_" }
                $failed++
                continue
            }
        }
        $pkg = Read-Inf $i.FullName
        $vtext = if ($pkg.Date) { '{0:MM/dd/yyyy},{1}' -f $pkg.Date, $pkg.Version } else { 'no DriverVer' }
        Say "${d}: $(if ($Plan) { 'would stage' } else { 'staged' }) $($i.Name) ($vtext; IDs: $($pkg.Ids -join ' '))"
        if (-not $NeverMark.ContainsKey($d) -and $pkg.Date) {
            [void]$matchInfs.Add([ordered]@{ dir = $d; inf = $i.Name; date = $pkg.Date.ToString('yyyy-MM-dd'); version = $pkg.Version.ToString(); ids = @($pkg.Ids) })
        }
        if ($NeverMark.ContainsKey($d)) {
            foreach ($sv in $pkg.Services) { $images += [pscustomobject]@{ Dir = $d; Inf = $i; Pkg = $pkg; Service = $sv.Name; Binary = $sv.Binary } }
        }
        foreach ($dev in $devices) {
            $hit = $false
            foreach ($id in $dev.Ids) { if ($pkg.Ids -contains $id) { $hit = $true; break } }
            if (-not $hit) { continue }
            $cur = Get-DriverOf $dev.Id
            $now = if ($cur) { '{0} {1:MM/dd/yyyy},{2}' -f (Split-Path $cur.Inf -Leaf), $cur.Date, $cur.Version } else { 'no driver' }
            if (-not $dev.Present) { $now += ', not present' }
            $what = $null
            if ($NeverMark.ContainsKey($d)) {
                $what = "not marked ($($NeverMark[$d]))"
            } elseif ($MarkOnlyIfNoDriver.ContainsKey($d) -and $cur) {
                $what = "not marked ($($MarkOnlyIfNoDriver[$d]))"
            } elseif (-not $cur -or (Test-Newer $pkg $cur)) {
                $what = if ($dev.Present) { 'marked for reinstall' } else { 'marked for reinstall (not present: PnP installs it from the store when it comes back)' }
                if (-not $mark.Contains($dev.Id)) { [void]$mark.Add($dev.Id) }
                if (-not $dev.Present) { $absent[$dev.Id] = $true }
                $old = $expect[$dev.Id]
                if (-not $old -or (Test-Newer $old $pkg)) {
                    $expect[$dev.Id] = [pscustomobject]@{ Id = $dev.Id; Name = $dev.Name; Dir = $d; Inf = $i.Name; Date = $pkg.Date; Version = $pkg.Version }
                }
            } else {
                $what = 'up to date'
            }
            Say "    $($dev.Id) [$now]: $what"
        }
    }
}

# 3b. The storage hosts' services: point ImagePath at the new image.
# $repoint: the ones to write (service, new ImagePath), $svcExpect: what the
# follow-up check should find.
$store = if ($FakeStore) { $FakeStore } else { Join-Path $Sys 'DriverStore\FileRepository' }
$repoint = @()
$svcExpect = @()
foreach ($r in $images) {
    $tag = "$($r.Dir): service $($r.Service)"
    $nv = '{0:MM/dd/yyyy},{1}' -f $r.Pkg.Date, $r.Pkg.Version
    $cur = Get-ServiceImage $r.Service
    if (-not $cur) { Say "${tag}: not installed here, nothing to point (its device's first install sets it up)."; continue }
    $oldInf = Join-Path (Split-Path -Parent (Resolve-ImageFile $cur)) $r.Inf.Name
    if (-not (Test-Path -LiteralPath $oldInf)) { Say "${tag}: ImagePath $cur is not in a $($r.Inf.Name) package; left alone (an offline install, install.cmd W:\ from WinPE, updates it)."; continue }
    $old = Read-Inf $oldInf
    $ov = if ($old.Date) { '{0:MM/dd/yyyy},{1}' -f $old.Date, $old.Version } else { 'no DriverVer' }
    if (-not $r.Pkg.Date -or ($old.Date -and -not (Test-Newer $r.Pkg $old))) { Say "${tag}: up to date (ImagePath $cur, $ov)."; continue }
    $diff = Compare-InfBody $oldInf $r.Inf.FullName
    if ($diff) { Say "${tag}: left on $cur ($ov): the INF changed beyond DriverVer ($diff), so the new image needs the new INF; an offline install (install.cmd W:\ from WinPE) updates it."; continue }
    $src = Join-Path $r.Inf.DirectoryName $r.Binary
    if (-not (Test-Path -LiteralPath $src)) { Say "${tag}: no $($r.Binary) in drivers\$($r.Dir)."; $failed++; continue }
    $to = $null
    if (-not $Plan -or $FakeStore) { $to = Find-StagedCopy $store $r.Inf.Name $src }
    if (-not $to) {
        if ($Plan) {
            $to = [pscustomobject]@{ ImagePath = "\SystemRoot\System32\DriverStore\FileRepository\$($r.Inf.Name.ToLowerInvariant())_arm64_<staged>\$($r.Binary)"; File = $null }
        } else { Say "${tag}: the staged copy of $($r.Binary) is not in $store; left on $cur."; $failed++; continue }
    }
    if (-not $Plan) {
        # The boot loader checks the image's signature; never point a
        # service at a file that does not have a good one.
        $sig = Get-AuthenticodeSignature -LiteralPath $to.File
        if ($sig.Status -eq 'NotSigned' -or $sig.Status -eq 'HashMismatch') { Say "${tag}: $($to.File) signature: $($sig.Status); left on $cur."; $failed++; continue }
    }
    if ($cur -ieq $to.ImagePath) { Say "${tag}: up to date (ImagePath $cur)."; continue }
    Say "${tag}: $(if ($Plan) { 'would point' } else { 'points' }) ImagePath at the new package's $($r.Binary): $($to.ImagePath) (now $cur, $ov; new $nv; the INFs differ only in DriverVer). At the next boot every device of $($r.Service) loads it."
    $repoint += [pscustomobject]@{ Service = $r.Service; Image = $to.ImagePath; Previous = $cur }
    $svcExpect += [ordered]@{ service = $r.Service; dir = $r.Dir; inf = $r.Inf.Name; image = $to.ImagePath; previous = $cur
                              date = $r.Pkg.Date.ToString('yyyy-MM-dd'); version = $r.Pkg.Version.ToString() }
}

# The firmware, before the restart that starts the drivers: once per chip
# (a Wi-Fi driver and bcm4345bt on one board need the same run).
$firmware = @()
$fwChips = @{}
foreach ($d in @('bcmwlwdi', 'bcmwlwifi', 'bcm4345bt')) {
    if (($dirs -contains $d) -and $WifiFirmware[$d].ContainsKey($Board)) {
        $c = $WifiFirmware[$d][$Board]
        if (-not $fwChips.ContainsKey($c)) { $fwChips[$c] = 1; $firmware += "$d $c" }
    }
}
foreach ($fw in $firmware) {
    $d, $chip = $fw -split ' '
    $fwScript = Join-Path $here 'install-firmware.ps1'
    $later = "powershell -ExecutionPolicy Bypass -File `"$fwScript`" -Chip $chip"
    if ($Plan) { Say "${d}: would run install-firmware.ps1 -Chip $chip (Wi-Fi firmware and Bluetooth patchram, downloaded: not in the package)."; continue }
    if (-not (Test-Path -LiteralPath $fwScript)) { Say "${d}: no install-firmware.ps1 in the package; Wi-Fi will not start and Bluetooth runs its ROM firmware without these files."; $failed++; continue }
    # A native PowerShell: an x86 one (Windows 10 on Arm may start that)
    # sees System32 redirected, and the driver reads System32\drivers\brcm.
    $ps = Native 'WindowsPowerShell\v1.0\powershell.exe'
    Say "${d}: install-firmware.ps1 -Chip $chip (Wi-Fi firmware and Bluetooth patchram)..."
    # 2>&1 under 'Stop' turns the child's first stderr line into a
    # terminating error in Windows PowerShell 5.1.
    $ErrorActionPreference = 'Continue'
    $o = & $ps -NoProfile -ExecutionPolicy Bypass -File $fwScript -Chip $chip 2>&1
    $rc = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    $o | ForEach-Object { Say "    $_" }
    if ($rc -ne 0) {
        Say "${d}: the firmware is not installed (exit $rc). The drivers are staged; Wi-Fi starts and Bluetooth loads its patchram once the files are in place: with a network, run $later and restart."
    }
}

$unmap = @()
if ($build -lt 22000) {
    foreach ($d in $dirs) { if ($UnmapOnWin10.ContainsKey($d)) { $unmap += $UnmapOnWin10[$d] } }
}
foreach ($u in $unmap) {
    $f = $u -split ' '
    Say "$(if ($Plan) { 'Would remove' } else { 'Removing' }) $($f[1]) from the DriverDatabase entry for $($f[0]) (Windows 10: the package's driver takes that ID)."
}

# 4a. The audio instances an older package left behind.
$audioCleanup = $false
if ($dirs -contains 'csaudiork3x' -or $dirs -contains 'rk3xi2sbus') {
    $aud = @($devices | Where-Object { $_.Id.StartsWith('CSAUDIO\RK&CLTR\', [StringComparison]::OrdinalIgnoreCase) })
    $live = @{}
    foreach ($a in $aud) { if ($a.Present -and $a.Parent) { $live[$a.Parent.ToUpperInvariant()] = $a.Id } }
    foreach ($a in $aud) {
        $leaf = ($a.Id -split '\\')[-1]
        if (-not $a.Present -and $a.Parent -and $live.ContainsKey($a.Parent.ToUpperInvariant())) {
            $ne = @($devices | Where-Object { -not $_.Present -and $_.Parent -ieq $a.Id -and $_.Id.StartsWith('SWD\MMDEVAPI\', [StringComparison]::OrdinalIgnoreCase) }).Count
            Say "audio: $($a.Id) is not present, $($live[$a.Parent.ToUpperInvariant()]) replaced it on $($a.Parent): the boot check removes it and its $ne non-present endpoint(s) and renumbers the endpoint names."
            $audioCleanup = $true
        } elseif ($a.Present -and $leaf -notmatch '^[0-9A-Fa-f]{8}$') {
            Say "audio: $($a.Id) has an instance ID from before rk3xi2sbus named the audio devices after the SAI: after the restart it comes back as CSAUDIO\RK&CLTR\<SAI base>, and the boot check removes the old instance and its endpoints and renumbers the endpoint names."
            $audioCleanup = $true
        }
    }
}

# expected.json for verify-bound.ps1.
function Get-Expected {
    $devs = @($mark | ForEach-Object {
        $e = $expect[$_]
        $o = [ordered]@{ id = $e.Id; name = $e.Name; dir = $e.Dir; inf = $e.Inf
                    date = $(if ($e.Date) { $e.Date.ToString('yyyy-MM-dd') } else { '' }); version = $e.Version.ToString() }
        # Not present at the install, marked: verify-bound.ps1 says so and
        # checks it only once it is back.
        if ($script:absent[$_]) { $o['absent'] = $true }
        $o
    })
    $m = @($script:matchInfs | Where-Object { $_ })
    $sv = @($script:svcExpect | Where-Object { $_ })
    $o = [ordered]@{ package = $pkgVer; board = $Board; created = (Get-Date -Format s); devices = $devs; match = $m; services = $sv; audio = [bool]$script:audioCleanup }
    ConvertTo-Json -InputObject $o -Depth 5
}

$followup = "at the next boot the SYSTEM task $VerifyTask checks that the $($mark.Count) marked device(s) took the new driver ($($absent.Count) not present now: checked once they are back) and that the $($repoint.Count) service(s) pointed at a new image still are (sc qc)$(if ($audioCleanup) { ', removes the audio devices an older package left behind' }), marks any device that did not once more and asks for one more restart (it restarts by itself only when nobody is signed in), then removes itself. Log: $state\verify-bound.log."

if ($Plan) {
    Say "$($mark.Count) device(s) would be marked for reinstall ($($absent.Count) of them not present)."
    Say "$($repoint.Count) service(s) would be pointed at the new package's image."
    Say $(if ($mark.Count -or $repoint.Count -or $audioCleanup) { "Follow-up check (would be set up): $followup" } else { 'Follow-up check: none, nothing would be marked or pointed.' })
    if ($ExpectedOut) { Get-Expected | Out-File -FilePath $ExpectedOut -Encoding utf8 }
    exit $(if ($failed) { 1 } else { 0 })
}

# A folder only SYSTEM and administrators may write to (the SYSTEM task runs
# the scripts in it); a user may have made %ProgramData%\RK3576 first, so its
# owner and ACL are set too.
function Set-AdminOnly([string]$dir) {
    $acl = New-Object System.Security.AccessControl.DirectorySecurity
    $acl.SetAccessRuleProtection($true, $false)
    $acl.SetOwner((New-Object System.Security.Principal.SecurityIdentifier 'S-1-5-32-544'))
    $inh = [System.Security.AccessControl.InheritanceFlags]'ContainerInherit, ObjectInherit'
    $prop = [System.Security.AccessControl.PropagationFlags]::None
    foreach ($r in @(('S-1-5-18', 'FullControl'), ('S-1-5-32-544', 'FullControl'), ('S-1-5-32-545', 'ReadAndExecute'))) {
        $sid = New-Object System.Security.Principal.SecurityIdentifier $r[0]
        $acl.AddAccessRule((New-Object System.Security.AccessControl.FileSystemAccessRule $sid, $r[1], $inh, $prop, 'Allow'))
    }
    Set-Acl -LiteralPath $dir -AclObject $acl
}

function Register-Followup {
    if ($state -match '\s') { throw "the follow-up folder has a space in its path: $state" }
    $top = Split-Path -Parent $state
    foreach ($dir in $top, $state) {
        if (Test-Path -LiteralPath $dir) {
            if ((Get-Item -LiteralPath $dir -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "$dir is a link" }
        } else { New-Item -ItemType Directory -Path $dir | Out-Null }
        Set-AdminOnly $dir
    }
    Get-ChildItem -LiteralPath $state -Force | Remove-Item -Recurse -Force
    foreach ($f in 'verify-bound.ps1', 'mark-reinstall.ps1') {
        Copy-Item -LiteralPath (Join-Path $here $f) -Destination $state -Force
    }
    Get-Expected | Out-File -FilePath (Join-Path $state 'expected.json') -Encoding utf8
    '{ "retries": 0, "max": 1 }' | Out-File -FilePath (Join-Path $state 'state.json') -Encoding ascii
    Unregister-ScheduledTask -TaskName 'rk3576-drivers-restart-notice' -Confirm:$false -ErrorAction SilentlyContinue
    $a = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -File $state\verify-bound.ps1"
    $t = New-ScheduledTaskTrigger -AtStartup
    $t.Delay = 'PT2M'
    $p = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -LogonType ServiceAccount -RunLevel Highest
    $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 30)
    Register-ScheduledTask -TaskName $VerifyTask -Action $a -Trigger $t -Principal $p -Settings $s -Force | Out-Null
}

if ($mark.Count -or $unmap.Count -or $repoint.Count) {
    # The task runs mark-reinstall.ps1 from a folder with no spaces in it.
    if ($work -match '\s') { Say "The work folder has a space in its path: $work"; exit 1 }
    New-Item -ItemType Directory -Path $work | Out-Null
    Copy-Item -LiteralPath (Join-Path $here 'mark-reinstall.ps1') -Destination $work -Force
    $mark | Out-File -FilePath (Join-Path $work 'reinstall.txt') -Encoding ascii
    if ($unmap.Count) { $unmap | Out-File -FilePath (Join-Path $work 'unmap.txt') -Encoding ascii }
    if ($repoint.Count) { $repoint | ForEach-Object { "$($_.Service)`t$($_.Image)" } | Out-File -FilePath (Join-Path $work 'images.txt') -Encoding ascii }
    $ml = $null
    try { $ml = Invoke-MarkTask $work } catch { Say "$_."; $failed++; $ml = @() }
    if ($null -eq $ml) { Say 'mark-reinstall.ps1 did not run (no log after 90 s).'; $failed++ }
    elseif ($ml.Count) {
        $ml | ForEach-Object { Say "  $_" }
        foreach ($id in $mark) {
            $k = "HKLM:\SYSTEM\CurrentControlSet\Enum\$id"
            $cf = 0
            try { $cf = [int](Get-ItemProperty -LiteralPath $k -Name ConfigFlags).ConfigFlags } catch { }
            if (-not ($cf -band 0x20)) { Say ("{0}: ConfigFlags 0x{1:x8}, the reinstall bit is not set." -f $id, $cf); $failed++ }
        }
        foreach ($u in $unmap) {
            $f = $u -split ' '
            if (Get-ItemProperty -LiteralPath "HKLM:\DRIVERS\DriverDatabase\DeviceIds\$($f[0])" -Name $f[1] -ErrorAction SilentlyContinue) {
                Say "$($f[0]): $($f[1]) is still in the DriverDatabase."; $failed++
            }
        }
        foreach ($r in $repoint) {
            $now = Get-ServiceImage $r.Service
            if ($now -ine $r.Image) { Say "service $($r.Service): ImagePath is $now, not $($r.Image)."; $failed++; continue }
            Say "service $($r.Service): ImagePath $($r.Image). If Windows does not start with it, from WinPE: reg load HKLM\T W:\Windows\System32\config\SYSTEM, reg add HKLM\T\ControlSet001\Services\$($r.Service) /v ImagePath /t REG_EXPAND_SZ /d `"$($r.Previous)`" /f, reg unload HKLM\T (ControlSet001, or the set HKLM\T\Select Current names). Do not delete the new package from the DriverStore while no device is bound to it: the service runs from it."
        }
    }
}
Say "$($mark.Count) device(s) marked for reinstall ($($absent.Count) of them not present), $($repoint.Count) service(s) pointed at the new image."
if ($mark.Count -or $repoint.Count -or $audioCleanup) {
    try { Register-Followup; Say "Follow-up check set up: $followup" }
    catch { Say "Could not set up the follow-up check ($_): if a device keeps its old driver after the restart, run install.cmd /online again."; $failed++ }
}

try {
    New-Item -ItemType Directory -Force -Path $work | Out-Null
    $log | Out-File -FilePath (Join-Path $work 'install-online.log') -Encoding utf8
} catch { }
if ($failed) {
    Write-Host "$failed step(s) failed (log: $work\install-online.log)."
    exit 1
}
Write-Host "RK3576 drivers $pkgVer staged. Restart Windows (shutdown /r /t 0): the marked devices install at the next boot$(if ($repoint.Count) { ', the storage hosts load their new image' })$(if ($mark.Count -or $repoint.Count -or $audioCleanup) { ", and $VerifyTask checks two minutes later that they took the new driver" })."
exit 0
