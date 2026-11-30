# install-online.ps1 - install.cmd /online: put the driver package for one
# board into this running Windows without starting any of it.
#
#   install-online.ps1 -Board tspi3m|cm5io|rock4d [-Optional] [-Plan]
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
#    On Windows 10 the same task also removes stornvme.inf from the
#    DriverDatabase entry for PCI\CC_010802 when rk3xnvme is in the list,
#    so the NVMe controller takes rk3xnvme (see rk3xnvme's README).
# 3a. Wi-Fi (bcmwlwdi on Windows 10, bcmwlwifi on Windows 11 up to 23H2)
#    or Bluetooth (bcm4345bt) in the list: runs install-firmware.ps1
#    -Chip 43456 (TaishanPi 3M) or 43752 (CM5-IO) in a native PowerShell,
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
# 5. Asks for a restart. Nothing else is changed.
#
# -Plan does step 3's matching, prints what would be marked, and
# changes nothing (no certutil, pnputil or scheduled task). CI runs it.
# With -Plan only, for tests: -FakeDevices F.json takes the devices from F
# instead of this Windows ([{"Id", "Name", "Ids": [...], "Driver": null or
# {"Inf", "Date", "Version"}}]), and -ExpectedOut F writes the expected.json
# step 4 would write.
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
    'dwcsdhc' = 'eMMC host: Windows may be running from it; staged only, it is taken by an offline install (install.cmd W:\ from WinPE)'
    'dwcmshc' = 'SD/SDIO host: Windows may be running from it; staged only, it is taken by an offline install (install.cmd W:\ from WinPE)'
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
    'bcmwlwdi' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752' }
    'bcm4345bt' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752' }
    'bcmwlwifi' = @{ 'tspi3m' = '43456'; 'cm5io' = '43752' }
}
$MarkOnlyIfNoDriver = @{
    'dwc_eqos' = 'network adapter with a driver: staged only, so a remote session keeps its connection'
    'dwc_eqos10' = 'network adapter with a driver: staged only, so a remote session keeps its connection'
}

# The parts of an INF this needs: DriverVer and the IDs of its models sections.
function Read-Inf([string]$path) {
    $sec = @{}
    $cur = $null
    foreach ($raw in Get-Content -LiteralPath $path) {
        # Drop a comment: a ';' outside double quotes.
        $l = ''
        $q = $false
        foreach ($c in $raw.ToCharArray()) {
            if ($c -eq '"') { $q = -not $q }
            elseif ($c -eq ';' -and -not $q) { break }
            $l += $c
        }
        $l = $l.Trim()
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
    [pscustomobject]@{ Path = $path; Date = $date; Version = $ver; Ids = @($ids) }
}

$fake = @{}
if ($FakeDevices -or $ExpectedOut) {
    if (-not $Plan) { Write-Host '-FakeDevices and -ExpectedOut go with -Plan only.'; exit 2 }
}
if ($FakeDevices) {
    # Windows PowerShell 5.1 passes a JSON array down the pipeline as one object.
    $arr = Get-Content -LiteralPath $FakeDevices -Raw | ConvertFrom-Json
    foreach ($f in $arr) { $fake[$f.Id] = $f }
}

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

Say 'Present devices...'
if ($FakeDevices) {
    $devices = @($fake.Values | ForEach-Object {
        [pscustomobject]@{ Id = $_.Id; Name = $_.Name; Ids = @($_.Ids | ForEach-Object { $_.ToUpperInvariant() }) }
    })
} else {
    $devices = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object {
        $ids = @($_.HardwareID) + @($_.CompatibleID) | Where-Object { $_ } | ForEach-Object { $_.ToUpperInvariant() }
        [pscustomobject]@{ Id = $_.InstanceId; Name = $_.FriendlyName; Ids = @($ids) }
    })
}
Say "  $($devices.Count) present."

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
        foreach ($dev in $devices) {
            $hit = $false
            foreach ($id in $dev.Ids) { if ($pkg.Ids -contains $id) { $hit = $true; break } }
            if (-not $hit) { continue }
            $cur = Get-DriverOf $dev.Id
            $now = if ($cur) { '{0} {1:MM/dd/yyyy},{2}' -f (Split-Path $cur.Inf -Leaf), $cur.Date, $cur.Version } else { 'no driver' }
            $what = $null
            if ($NeverMark.ContainsKey($d)) {
                $what = "not marked ($($NeverMark[$d]))"
            } elseif ($MarkOnlyIfNoDriver.ContainsKey($d) -and $cur) {
                $what = "not marked ($($MarkOnlyIfNoDriver[$d]))"
            } elseif (-not $cur -or (Test-Newer $pkg $cur)) {
                $what = 'marked for reinstall'
                if (-not $mark.Contains($dev.Id)) { [void]$mark.Add($dev.Id) }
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

# expected.json for verify-bound.ps1.
function Get-Expected {
    $devs = @($mark | ForEach-Object {
        $e = $expect[$_]
        [ordered]@{ id = $e.Id; name = $e.Name; dir = $e.Dir; inf = $e.Inf
                    date = $(if ($e.Date) { $e.Date.ToString('yyyy-MM-dd') } else { '' }); version = $e.Version.ToString() }
    })
    $m = @($script:matchInfs | Where-Object { $_ })
    $o = [ordered]@{ package = $pkgVer; board = $Board; created = (Get-Date -Format s); devices = $devs; match = $m }
    ConvertTo-Json -InputObject $o -Depth 5
}

$followup = "at the next boot the SYSTEM task $VerifyTask checks that the $($mark.Count) marked device(s) took the new driver, marks any that did not once more and asks for one more restart (it restarts by itself only when nobody is signed in), then removes itself. Log: $state\verify-bound.log."

if ($Plan) {
    Say "$($mark.Count) device(s) would be marked for reinstall."
    Say $(if ($mark.Count) { "Follow-up check (would be set up): $followup" } else { 'Follow-up check: none, nothing would be marked.' })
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

if ($mark.Count -or $unmap.Count) {
    # The task runs mark-reinstall.ps1 from a folder with no spaces in it.
    if ($work -match '\s') { Say "The work folder has a space in its path: $work"; exit 1 }
    New-Item -ItemType Directory -Path $work | Out-Null
    Copy-Item -LiteralPath (Join-Path $here 'mark-reinstall.ps1') -Destination $work -Force
    $mark | Out-File -FilePath (Join-Path $work 'reinstall.txt') -Encoding ascii
    if ($unmap.Count) { $unmap | Out-File -FilePath (Join-Path $work 'unmap.txt') -Encoding ascii }
    $mlog = Join-Path $work 'mark-reinstall.log'
    Remove-Item -LiteralPath $mlog -ErrorAction SilentlyContinue
    $task = 'rk3576-drivers-mark'
    $tr = "powershell -NoProfile -ExecutionPolicy Bypass -File $work\mark-reinstall.ps1"
    & (Native 'schtasks.exe') /create /tn $task /ru SYSTEM /sc once /st 00:00 /f /tr $tr | Out-Null
    if ($LASTEXITCODE -ne 0) { Say "schtasks /create failed (exit $LASTEXITCODE)."; $failed++ }
    else {
        & (Native 'schtasks.exe') /run /tn $task | Out-Null
        for ($n = 0; $n -lt 90 -and -not (Test-Path -LiteralPath $mlog); $n++) { Start-Sleep -Seconds 1 }
        & (Native 'schtasks.exe') /delete /tn $task /f | Out-Null
        if (-not (Test-Path -LiteralPath $mlog)) { Say 'mark-reinstall.ps1 did not run (no log after 90 s).'; $failed++ }
        else {
            Get-Content -LiteralPath $mlog | ForEach-Object { Say "  $_" }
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
        }
    }
}
Say "$($mark.Count) device(s) marked for reinstall."
if ($mark.Count) {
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
Write-Host "RK3576 drivers $pkgVer staged. Restart Windows (shutdown /r /t 0): the marked devices install at the next boot$(if ($mark.Count) { ", and $VerifyTask checks two minutes later that they took the new driver" })."
exit 0
