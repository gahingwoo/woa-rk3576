# verify-bound.ps1 - the follow-up check of install.cmd /online, run as
# SYSTEM by the scheduled task rk3576-drivers-verify at each boot (2 minutes
# after startup) until it removes itself.
#
# install-online.ps1 writes expected.json next to this script: each device
# it marked for reinstall and the package DriverVer it should be on now.
# On 2026-11-27 PnP selected the new maliwddm for ACPI\RKCP7402\0 at the
# reinstall boot but never configured it; the GPU stayed on the older
# package and ConfigFlags was cleared. Marking that one device again and
# restarting bound the new one. This script does that, once:
#
# 1. Waits until PnP has no device installs pending (at most 10 minutes,
#    CMP_WaitNoPendingInstallEvents).
# 2. For each device of expected.json reads the bound driver
#    (DEVPKEY_Device_DriverInfPath, DriverDate, DriverVersion). A device is
#    done when that is the package's DriverVer or newer (date first, then
#    version, as PnP ranks them). An absent device is left alone. Then
#    the same for every other present device a staged INF matches
#    (expected.json "match": hardware or compatible ID), against the
#    oldest DriverVer among the INFs that match it: a device may come back
#    under another instance ID than the one marked (2026-11-29, CM5-IO: the
#    two SAI audio devices swapped IDs at the restart, one stayed on the old
#    csaudiork3x and this check still said every device took its driver).
# 3. All done: removes the task. Not done and the retry is not spent: marks
#    those devices again (ConfigFlags |= 0x20, mark-reinstall.ps1) and asks
#    for one more restart. It restarts by itself only when nobody is signed
#    in (no process of a user account), after a minute and a second check;
#    otherwise it tells the user (msg, a notice at sign-in, the Application
#    event log) and does not restart. Not done after the retry: logs it and
#    removes the task.
# A device expected.json says was not present at the install ("absent":
# true, marked so it reinstalls when it comes back) is reported as such
# while it is still absent, and checked like the others once it is back.
# 2a. The storage hosts' services install-online.ps1 pointed at a new image
#    (expected.json "services"): `sc qc <service>` BINARY_PATH_NAME must
#    still be that path and the file must be there. Otherwise it says so
#    (log and an Application event); it does not change the service or
#    restart for it (install.cmd /online again sets it).
# 2b. The audio devices an older package left behind (expected.json
#    "audio": true). rk3xi2sbus names each SAI's audio child after the SAI's
#    MMIO base (CSAUDIO\RK&CLTR\2A610000); a package from before that named
#    them 0 or 3&...&0&0. After the update the old instances stay as
#    non-present devices, with their non-present endpoints
#    (SWD\MMDEVAPI\...), and Windows numbers the new endpoints after them:
#    "Microphone (4- Rockchip I2S Audio (WDM))" (2026-11-30, both boards).
#    The number comes from a property of the audio device,
#    {b3f8fa53-0004-438e-9003-51a46e139bfc},7 (0: none, n: "n+1- "), given
#    once when the device first arrives (the lowest one no device of that
#    name has) and kept. So this:
#    - removes (pnputil /remove-device) each non-present CSAUDIO\RK&CLTR
#      instance whose SAI (its last parent) has a present one now, and the
#      non-present endpoints of those; it checks each is still not present
#      just before. A present device, or a non-present one of a present
#      audio device (an unplugged jack), is never removed;
#    - then gives each present audio device whose number is out of range
#      (as high as the count of the instances left, or more) the lowest
#      free one, so the two SAIs are back to "" and "2- " as before the
#      update. The endpoints take the names at the next boot.
#    It does not restart the audio services: on the TaishanPi 3M (Windows
#    10) stopping Audiosrv and AudioEndpointBuilder hung the board until the
#    watchdog reset it, three times out of three (2026-11-30).
# Never re-marked whatever expected.json says: the SD/eMMC hosts (dwcsdhc,
# dwcmshc), and the Ethernet adapter (dwc_eqos, dwc_eqos10) once it has any
# driver.
# It never installs a driver or restarts a device itself.
#
#   verify-bound.ps1                      the boot check
#   verify-bound.ps1 -Notice              shows notice.txt (the sign-in task)
#   verify-bound.ps1 -Simulate fake.json  the check against made-up devices
#                                         and sign-ins; prints WOULD lines for
#                                         what it would change, writes only
#                                         reinstall.txt, state.json and the
#                                         log (CI runs it)
# Simulate file: {"devices": {"<instance>": {"inf": "oem71.inf", "date":
# "2026-11-27", "version": "5.59.40.53", "problem": 0}, ...}, "owners":
# ["S-1-5-18", "S-1-5-21-..."]}; a device missing from "devices" is absent,
# one with no "inf" has no driver; "ids": [...] on a device makes it present
# for the match scan. "services": {"<service>": "<BINARY_PATH_NAME>"} stands
# in for sc qc (a service missing from it is not installed). "pnp":
# [{"id", "present": true or false, "parent", "index", "name"}] stands in
# for the audio devices and endpoints of step 2b.
# Log: verify-bound.log next to this script.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param(
    [string]$Simulate,
    [switch]$Notice
)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$TaskName = 'rk3576-drivers-verify'
$NoticeTask = 'rk3576-drivers-restart-notice'
$noticeFile = Join-Path $here 'notice.txt'

if ($Notice) {
    if (Test-Path -LiteralPath $noticeFile) {
        Add-Type -AssemblyName PresentationFramework
        $t = (Get-Content -LiteralPath $noticeFile) -join "`r`n"
        [void][System.Windows.MessageBox]::Show($t, 'RK3576 drivers')
    }
    exit 0
}

$sim = $null
if ($Simulate) { $sim = Get-Content -LiteralPath $Simulate -Raw | ConvertFrom-Json }
$logFile = Join-Path $here 'verify-bound.log'
$out = New-Object System.Collections.ArrayList
function Say([string]$t) { [void]$script:out.Add($t); Write-Host $t }
function Save-Log { try { $script:out | Out-File -FilePath $script:logFile -Encoding utf8 -Append } catch { } }

$NeverMark = @('dwcsdhc', 'dwcmshc')
$MarkOnlyIfNoDriver = @('dwc_eqos', 'dwc_eqos10')

# PnP's order between two packages for one device: the later date wins,
# then the higher version. $a and $b: @{ Date = [DateTime]; Version = [version] }.
function Test-Older($a, $b) {
    if (-not $a.Date) { return $true }
    if (-not $b.Date) { return $false }
    if ($a.Date -ne $b.Date) { return $a.Date -lt $b.Date }
    return $a.Version -lt $b.Version
}

function ConvertTo-Ver($date, $ver) {
    $d = $null
    if ($date) { $d = ([DateTime]$date).Date }
    $v = [version]'0.0.0.0'
    try { if ($ver) { $v = [version]$ver } } catch { }
    @{ Date = $d; Version = $v }
}

# The bound driver of one device: $null when absent, Inf $null for no driver.
function Get-Bound([string]$id) {
    if ($sim) {
        $p = $sim.devices.PSObject.Properties[$id]
        if (-not $p) { return $null }
        $d = $p.Value
        $v = ConvertTo-Ver $d.date $d.version
        return [pscustomobject]@{ Inf = $d.inf; Date = $v.Date; Version = $v.Version; Problem = [int]$d.problem }
    }
    $dev = Get-PnpDevice -InstanceId $id -PresentOnly -ErrorAction SilentlyContinue
    if (-not $dev) { return $null }
    $keys = 'DEVPKEY_Device_DriverInfPath', 'DEVPKEY_Device_DriverDate', 'DEVPKEY_Device_DriverVersion', 'DEVPKEY_Device_ProblemCode'
    $p = @{}
    foreach ($x in Get-PnpDeviceProperty -InstanceId $id -KeyName $keys -ErrorAction SilentlyContinue) { $p[$x.KeyName] = $x.Data }
    $v = ConvertTo-Ver $p['DEVPKEY_Device_DriverDate'] $p['DEVPKEY_Device_DriverVersion']
    $prob = 0
    if ($p['DEVPKEY_Device_ProblemCode']) { $prob = [int]$p['DEVPKEY_Device_ProblemCode'] }
    [pscustomobject]@{ Inf = $p['DEVPKEY_Device_DriverInfPath']; Date = $v.Date; Version = $v.Version; Problem = $prob }
}

# Is anyone signed in? Any process of a user account: a local or domain
# account (S-1-5-21-...) or a Microsoft Entra one (S-1-12-...). SSH and
# remote desktop sessions count. Service, DWM and font driver accounts not.
function Test-UserPresent($sids) {
    foreach ($s in @($sids)) { if ("$s" -match '^S-1-(5-21|12)-') { return $true } }
    return $false
}

function Get-OwnerSids {
    if ($sim) { return @($sim.owners) }
    $r = @()
    foreach ($p in Get-CimInstance Win32_Process -ErrorAction SilentlyContinue) {
        try { $r += (Invoke-CimMethod -InputObject $p -MethodName GetOwnerSid -ErrorAction Stop).Sid } catch { }
    }
    $r
}

# System32 as this process can open it: Sysnative from an x86 PowerShell
# (Windows 10 on Arm), which sees SysWOW64 as System32.
$Sys = Join-Path $env:SystemRoot 'System32'
if (-not [Environment]::Is64BitProcess) {
    $n = Join-Path $env:SystemRoot 'Sysnative'
    if (Test-Path -LiteralPath $n) { $Sys = $n }
}

# BINARY_PATH_NAME of `sc qc <name>`, $null without the service. The 64-bit
# registry view's ImagePath when sc's output has no such line.
function Get-BinaryPath([string]$name) {
    if ($sim) {
        $p = $null
        if ($sim.PSObject.Properties['services']) { $p = $sim.services.PSObject.Properties[$name] }
        if ($p) { return [string]$p.Value }
        return $null
    }
    # No 2> here: under Stop, Windows PowerShell 5.1 turns a native
    # stderr line into an error. sc writes its failures to stdout.
    $o = @(& (Join-Path $Sys 'sc.exe') qc $name)
    if ($LASTEXITCODE -eq 0) {
        foreach ($l in $o) { if ($l -match '^\s*BINARY_PATH_NAME\s*:\s*(.+?)\s*$') { return $Matches[1] } }
    }
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Registry64)
    $k = $base.OpenSubKey("SYSTEM\CurrentControlSet\Services\$name")
    if (-not $k) { $base.Close(); return $null }
    try { return $k.GetValue('ImagePath', $null, [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames) }
    finally { $k.Close(); $base.Close() }
}

# An ImagePath or BINARY_PATH_NAME relative to the Windows folder, without
# quotes, \??\ and the \SystemRoot\ prefix, for comparing two of them. sc
# qc puts \SystemRoot\ in front of a boot-start driver's ImagePath that
# already has it: 2026-11-30, CM5-IO, Windows 11 23H2, dwcsdhc (BOOT_START)
# with ImagePath \SystemRoot\System32\DriverStore\...\dwcsdhc.sys showed
# BINARY_PATH_NAME \SystemRoot\\SystemRoot\System32\..., while the loader
# had loaded that file. A relative ImagePath (System32\...) is the same file.
function Get-ImageRel([string]$image) {
    $p = $image.Trim().Trim('"')
    if ($p.StartsWith('\??\')) { $p = $p.Substring(4) }
    $win = $env:SystemRoot.TrimEnd('\') + '\'
    do {
        $q = $p
        $p = $p -replace '^\\SystemRoot\\', '' -replace '^%SystemRoot%\\', ''
        if ($p.StartsWith($win, [StringComparison]::OrdinalIgnoreCase)) { $p = $p.Substring($win.Length) }
    } while ($p -ne $q)
    $p
}

# The file an ImagePath names (\SystemRoot\System32\... through $Sys).
function Resolve-ImageFile([string]$image) {
    $p = Get-ImageRel $image
    if ($p -match '^System32\\(.*)$') { return (Join-Path $Sys $Matches[1]) }
    if ($p -notmatch '^[A-Za-z]:\\|^\\\\') { return (Join-Path $env:SystemRoot $p) }
    $p
}

function Act([string]$what, [scriptblock]$do) {
    if ($sim) { Say "WOULD $what"; return }
    try { & $do } catch { Say "  failed: $what ($_)" }
}

function Remove-Tasks {
    foreach ($t in $TaskName, $NoticeTask) {
        Act "delete task $t" { Unregister-ScheduledTask -TaskName $t -Confirm:$false -ErrorAction SilentlyContinue }
    }
}

function Write-Event([string]$type, [string]$text) {
    Act "log event ($type): $text" { & eventcreate /l APPLICATION /so RK3576-drivers /t $type /id 100 /d $text | Out-Null }
}

# 2b. The audio devices and their endpoints: Id, Present, Parent, Index
# (the endpoint name number), Name.
$AudioPrefix = 'CSAUDIO\RK&CLTR\'
$EndpointPrefix = 'SWD\MMDEVAPI\'
$NameIndexKey = '{B3F8FA53-0004-438E-9003-51A46E139BFC} 7'
function Get-AudioNodes {
    if ($sim) {
        if (-not $sim.PSObject.Properties['pnp']) { return @() }
        return @($sim.pnp | ForEach-Object {
            $ix = $null
            if ($_.PSObject.Properties['index'] -and $null -ne $_.index) { $ix = [int]$_.index }
            [pscustomobject]@{ Id = $_.id; Present = [bool]$_.present; Parent = "$($_.parent)"; Index = $ix; Name = "$($_.name)" }
        })
    }
    @(Get-PnpDevice -ErrorAction SilentlyContinue | Where-Object {
        $_.InstanceId.StartsWith($AudioPrefix, [StringComparison]::OrdinalIgnoreCase) -or $_.InstanceId.StartsWith($EndpointPrefix, [StringComparison]::OrdinalIgnoreCase)
    } | ForEach-Object {
        $p = @{}
        foreach ($x in Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName 'DEVPKEY_Device_Parent', $NameIndexKey -ErrorAction SilentlyContinue) { $p[$x.KeyName] = $x.Data }
        $ix = $null
        if ($null -ne $p[$NameIndexKey]) { $ix = [int]$p[$NameIndexKey] }
        [pscustomobject]@{ Id = $_.InstanceId; Present = [bool]$_.Present; Parent = "$($p['DEVPKEY_Device_Parent'])"; Index = $ix; Name = $_.FriendlyName }
    })
}

# Sets the endpoint name number of a present device (DEVPROP_TYPE_UINT32).
function Set-NameIndex([string]$id, [int]$value) {
    if (-not ('Rk3576.CmProp' -as [type])) {
        Add-Type -Namespace Rk3576 -Name CmProp -MemberDefinition @'
[StructLayout(LayoutKind.Sequential)] public struct DEVPROPKEY { public Guid fmtid; public uint pid; }
[DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] public static extern uint CM_Locate_DevNodeW(out uint dn, string id, uint flags);
[DllImport("cfgmgr32.dll", CharSet = CharSet.Unicode)] public static extern uint CM_Set_DevNode_PropertyW(uint dn, ref DEVPROPKEY key, uint type, byte[] buf, uint size, uint flags);
'@
    }
    $dn = [uint32]0
    $r = [Rk3576.CmProp]::CM_Locate_DevNodeW([ref]$dn, $id, 0)
    if ($r -ne 0) { throw ('CM_Locate_DevNode {0}: 0x{1:x}' -f $id, $r) }
    $k = New-Object Rk3576.CmProp+DEVPROPKEY
    $k.fmtid = [guid]'b3f8fa53-0004-438e-9003-51a46e139bfc'
    $k.pid = 7
    $r = [Rk3576.CmProp]::CM_Set_DevNode_PropertyW($dn, [ref]$k, 7, [BitConverter]::GetBytes([uint32]$value), 4, 0)
    if ($r -ne 0) { throw ('CM_Set_DevNode_Property {0}: 0x{1:x}' -f $id, $r) }
}

function Invoke-AudioCleanup {
    $nodes = @(Get-AudioNodes)
    $audio = @($nodes | Where-Object { $_.Id.StartsWith($AudioPrefix, [StringComparison]::OrdinalIgnoreCase) })
    $live = @{}
    foreach ($a in $audio) { if ($a.Present -and $a.Parent) { $live[$a.Parent.ToUpperInvariant()] = $a.Id } }
    $stale = @($audio | Where-Object { -not $_.Present -and $_.Parent -and $live.ContainsKey($_.Parent.ToUpperInvariant()) })
    $staleIds = @{}
    foreach ($s in $stale) { $staleIds[$s.Id.ToUpperInvariant()] = $true }
    $eps = @($nodes | Where-Object { $_.Id.StartsWith($EndpointPrefix, [StringComparison]::OrdinalIgnoreCase) -and -not $_.Present -and $_.Parent -and $staleIds.ContainsKey($_.Parent.ToUpperInvariant()) })
    Say "audio: $(@($audio | Where-Object { $_.Present }).Count) present, $(@($audio | Where-Object { -not $_.Present }).Count) not present; $($stale.Count) left behind by an older package, with $($eps.Count) endpoint(s)"
    $removed = @{}
    foreach ($n in @($eps) + @($stale)) {
        $why = if ($staleIds.ContainsKey($n.Id.ToUpperInvariant())) { "replaced by $($live[$n.Parent.ToUpperInvariant()])" } else { "endpoint of $($n.Parent)" }
        if ($sim) { Say "WOULD remove-device $($n.Id) (not present, $why)"; $removed[$n.Id.ToUpperInvariant()] = $true; continue }
        # Still not present? Never remove a present device.
        $d = Get-PnpDevice -InstanceId $n.Id -ErrorAction SilentlyContinue
        if (-not $d -or $d.Present) { Say "audio: $($n.Id) is present now or gone; left alone"; continue }
        $o = @(& (Join-Path $Sys 'pnputil.exe') /remove-device $n.Id)
        if ($LASTEXITCODE -eq 0) { Say "audio: removed $($n.Id) (not present, $why)"; $removed[$n.Id.ToUpperInvariant()] = $true }
        else { Say "audio: pnputil /remove-device $($n.Id) failed (exit $LASTEXITCODE): $(($o | Where-Object { $_ }) -join ' ')" }
    }
    # The numbers: the instances left keep theirs while in range; a present
    # one out of range takes the lowest free one, in the order of its old one.
    $left = @($audio | Where-Object { -not $removed.ContainsKey($_.Id.ToUpperInvariant()) })
    $taken = @{}
    $move = @()
    foreach ($a in @($left | Sort-Object @{ e = { if ($null -eq $_.Index) { [int]::MaxValue } else { $_.Index } } }, Id)) {
        if ($null -eq $a.Index) { continue }
        if ($a.Index -lt $left.Count -and -not $taken.ContainsKey($a.Index)) { $taken[$a.Index] = $true }
        elseif ($a.Present) { $move += $a }
    }
    foreach ($a in $move) {
        $to = 0
        while ($taken.ContainsKey($to)) { $to++ }
        $taken[$to] = $true
        $shown = { param($i) if ($i) { "`"$($i + 1)- `"" } else { 'none' } }
        $what = "set the endpoint name number of $($a.Id) from $($a.Index) to $to (prefix $(& $shown $a.Index) -> $(& $shown $to); the endpoints take it at the next boot)"
        if ($sim) { Say "WOULD $what"; continue }
        try { Set-NameIndex $a.Id $to; Say "audio: $what" } catch { Say "audio: could not $what ($_)" }
    }
    foreach ($e in @($nodes | Where-Object { $_.Present -and $_.Id.StartsWith($EndpointPrefix, [StringComparison]::OrdinalIgnoreCase) -and $_.Parent.StartsWith($AudioPrefix, [StringComparison]::OrdinalIgnoreCase) })) {
        Say "audio: endpoint $($e.Name) [$($e.Id)]"
    }
}

Say "verify-bound $(Get-Date -Format s)$(if ($sim) { ' (simulated)' })"
try {
    $expFile = Join-Path $here 'expected.json'
    if (-not (Test-Path -LiteralPath $expFile)) {
        Say 'no expected.json: nothing to check'
        Remove-Tasks
        Save-Log
        exit 0
    }
    $exp = Get-Content -LiteralPath $expFile -Raw | ConvertFrom-Json
    $stFile = Join-Path $here 'state.json'
    $st = [pscustomobject]@{ retries = 0; max = 1 }
    if (Test-Path -LiteralPath $stFile) { $st = Get-Content -LiteralPath $stFile -Raw | ConvertFrom-Json }
    Say "package $($exp.package), board $($exp.board), staged $($exp.created); retry $($st.retries) of $($st.max) used"

    if (-not $sim) {
        try {
            Add-Type -Namespace Rk3576 -Name Cfg -MemberDefinition '[DllImport("cfgmgr32.dll")] public static extern uint CMP_WaitNoPendingInstallEvents(uint ms);'
            $w = [Rk3576.Cfg]::CMP_WaitNoPendingInstallEvents(600000)
            Say $(if ($w -eq 0) { 'no device installs pending' } else { "device installs still pending after 10 minutes (0x$('{0:x}' -f $w)); checking anyway" })
        } catch { Say "could not wait for pending device installs ($_); checking anyway" }
    }

    # The present devices a staged INF matches that expected.json does not
    # name: checked like the named ones, against the oldest matching INF.
    $named = @{}
    foreach ($e in @($exp.devices | Where-Object { $_ })) { $named[$e.id.ToUpperInvariant()] = $true }
    $infs = @($exp.match | Where-Object { $_ })
    $found = @()
    if ($infs.Count) {
        $present = @()
        if ($sim) {
            foreach ($p in $sim.devices.PSObject.Properties) {
                if ($p.Value.ids) { $present += [pscustomobject]@{ Id = $p.Name; Name = $p.Value.name; Ids = @($p.Value.ids | ForEach-Object { "$_".ToUpperInvariant() }) } }
            }
        } else {
            $present = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | ForEach-Object {
                [pscustomobject]@{ Id = $_.InstanceId; Name = $_.FriendlyName
                                   Ids = @(@($_.HardwareID) + @($_.CompatibleID) | Where-Object { $_ } | ForEach-Object { $_.ToUpperInvariant() }) }
            })
        }
        foreach ($dev in $present) {
            if ($named.ContainsKey($dev.Id.ToUpperInvariant())) { continue }
            $pick = $null
            foreach ($m in $infs) {
                $hit = $false
                foreach ($id in @($m.ids)) { if ($dev.Ids -contains "$id".ToUpperInvariant()) { $hit = $true; break } }
                if (-not $hit) { continue }
                if (-not $pick -or (Test-Older (ConvertTo-Ver $m.date $m.version) (ConvertTo-Ver $pick.date $pick.version))) { $pick = $m }
            }
            if ($pick) {
                $found += [pscustomobject]@{ id = $dev.Id; name = $dev.Name; dir = $pick.dir; inf = $pick.inf; date = $pick.date; version = $pick.version }
            }
        }
        Say "$($found.Count) other present device(s) matched by a staged INF"
    }

    # 2a. The services pointed at a new image.
    $svcBad = @()
    foreach ($sv in @($exp.services | Where-Object { $_ })) {
        $now = Get-BinaryPath $sv.service
        $tag = "service $($sv.service) ($($sv.dir))"
        if (-not $now) { Say "${tag}: not installed; wants $($sv.image)"; $svcBad += $sv.service; continue }
        if ((Get-ImageRel $now) -ine (Get-ImageRel $sv.image)) { Say "${tag}: BINARY_PATH_NAME is $now, wants $($sv.image) (the $($sv.inf) $($sv.date),$($sv.version) package); not changed here, install.cmd /online sets it again"; $svcBad += $sv.service; continue }
        if (-not $sim -and -not (Test-Path -LiteralPath (Resolve-ImageFile $now))) { Say "${tag}: BINARY_PATH_NAME $now, but there is no such file"; $svcBad += $sv.service; continue }
        Say "${tag}: done, BINARY_PATH_NAME $now"
    }
    if ($svcBad.Count) {
        Write-Event 'WARNING' "RK3576 drivers $($exp.package): the service(s) $($svcBad -join ', ') do not run the image this package set up. See $logFile."
    }

    if ($exp.PSObject.Properties['audio'] -and $exp.audio) {
        try { Invoke-AudioCleanup } catch { Say "audio: the clean-up did not run ($_)" }
    }

    $bad = New-Object System.Collections.ArrayList
    foreach ($e in @($exp.devices | Where-Object { $_ }) + $found) {
        $want = ConvertTo-Ver $e.date $e.version
        $wtext = '{0} {1},{2}' -f $e.inf, $e.date, $e.version
        $b = Get-Bound $e.id
        if (-not $b) {
            if ($e.PSObject.Properties['absent'] -and $e.absent) { Say "$($e.id) ($($e.dir)): absent, marked at the install; still absent, not checked (it takes $wtext when it comes back)" }
            else { Say "$($e.id) ($($e.dir)): absent, not checked" }
            continue
        }
        $btext = if ($b.Inf) { '{0} {1:yyyy-MM-dd},{2}' -f $b.Inf, $b.Date, $b.Version } else { 'no driver' }
        if ($b.Problem) { $btext += ", problem $($b.Problem)" }
        if ($b.Inf -and -not (Test-Older $b $want)) { Say "$($e.id) ($($e.dir)): done [$btext]"; continue }
        if ($NeverMark -contains $e.dir) { Say "$($e.id) ($($e.dir)): wants $wtext, has [$btext]; storage host, not re-marked"; continue }
        if ($MarkOnlyIfNoDriver -contains $e.dir -and $b.Inf) { Say "$($e.id) ($($e.dir)): wants $wtext, has [$btext]; network adapter with a driver, not re-marked"; continue }
        Say "$($e.id) ($($e.dir)): wants $wtext, has [$btext]; NOT BOUND"
        [void]$bad.Add($e.id)
    }

    if (-not $bad.Count) {
        Say 'every device took its new driver'
        Write-Event 'INFORMATION' "RK3576 drivers $($exp.package): every updated device took its new driver."
        Remove-Tasks
    } elseif ([int]$st.retries -ge [int]$st.max) {
        $t = "RK3576 drivers $($exp.package): $($bad.Count) device(s) still on the old driver after $($st.retries) retry: $($bad -join ', '). See $logFile."
        Say "giving up: $t"
        Write-Event 'WARNING' $t
        Remove-Tasks
    } else {
        $st.retries = [int]$st.retries + 1
        $st | ConvertTo-Json | Out-File -FilePath $stFile -Encoding ascii
        $bad | Out-File -FilePath (Join-Path $here 'reinstall.txt') -Encoding ascii
        Act "mark for reinstall: $($bad -join ' ')" {
            $ml = Join-Path $here 'mark-reinstall.log'
            Remove-Item -LiteralPath $ml -ErrorAction SilentlyContinue
            & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'mark-reinstall.ps1')
            Get-Content -LiteralPath $ml | ForEach-Object { Say "  $_" }
        }
        $t = "RK3576 drivers $($exp.package): $($bad.Count) device(s) did not take the new driver at this boot ($($bad -join ', ')). They are marked again; one more restart of Windows finishes the update."
        Say "retry $($st.retries) of $($st.max): marked again"
        Write-Event 'WARNING' $t
        $short = "One more restart of Windows finishes the RK3576 driver update: $($bad.Count) device(s) did not take the new driver at this boot and are marked again."
        $present = Test-UserPresent (Get-OwnerSids)
        if (-not $present -and -not $sim) {
            Start-Sleep -Seconds 60
            $present = Test-UserPresent (Get-OwnerSids)
        }
        if ($present) {
            Say 'a user is signed in: not restarting, telling them'
            $short | Out-File -FilePath $noticeFile -Encoding utf8
            Act "register task $NoticeTask (a notice at each sign-in until the next boot check)" {
                $a = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -WindowStyle Hidden -ExecutionPolicy Bypass -File $here\verify-bound.ps1 -Notice"
                $p = New-ScheduledTaskPrincipal -GroupId 'S-1-5-32-545' -RunLevel Limited
                $s = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
                Register-ScheduledTask -TaskName $NoticeTask -Action $a -Principal $p -Settings $s -Trigger (New-ScheduledTaskTrigger -AtLogOn) -Force | Out-Null
            }
            Act 'tell the signed-in users now' {
                # msg.exe is not in SysWOW64: from an x86 PowerShell
                # (Windows 10 on Arm) it is in Sysnative.
                $msg = Join-Path $env:SystemRoot 'System32\msg.exe'
                if (-not [Environment]::Is64BitProcess -and (Test-Path -LiteralPath (Join-Path $env:SystemRoot 'Sysnative\msg.exe'))) { $msg = Join-Path $env:SystemRoot 'Sysnative\msg.exe' }
                if (Test-Path -LiteralPath $msg) { & $msg * /time:86400 $short }
                else { Start-ScheduledTask -TaskName $NoticeTask }
            }
        } else {
            Say 'nobody is signed in: restarting in 60 seconds'
            Act 'restart in 60 seconds' { & shutdown /r /t 60 /d p:2:4 /c 'RK3576 drivers: restarting once to finish a driver update.' }
        }
    }
} catch {
    # A check that cannot run would fail at every boot: stop here.
    Say "FAILED: $_"
    Remove-Tasks
    Save-Log
    exit 1
}
Save-Log
exit 0
