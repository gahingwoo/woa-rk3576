# test_online.ps1 - the follow-up check of install.cmd /online against
# made-up devices, on any Windows (CI: a windows-2022 runner). Changes
# nothing on the machine: install-online.ps1 runs with -Plan -FakeDevices,
# verify-bound.ps1 with -Simulate.
#
#   test_online.ps1 [-Package <rk3576-drivers folder>] [-Live]
#
# Without -Package it makes a small package from the scripts next to it,
# with one made-up INF per driver it needs. With it (the real package) the
# same checks run against the real INFs.
#
# 1. Plan with seven fake devices: a GPU on an older maliwddm, an SAI bus
#    with no driver and a second SAI bus that is not present (old driver)
#    are marked; the SD host, the absent SDIO host (dwcmshc) and the
#    Ethernet adapter on old drivers and a codec on a newer one are not.
#    expected.json names the three marked ones with the DriverVer of their
#    package INF, the absent one as absent.
# 1b. The dwcmshc service (2026-11-30, CM5-IO: its ImagePath stayed on the
#    old package): with a fake ImagePath in an older package of the same
#    INF and a fake DriverStore, the plan points it at the new package's
#    copy of dwcmshc.sys (found by hash, not a decoy folder) and
#    expected.json lists it; an old INF that differs beyond DriverVer, or a
#    newer one, leaves it alone.
# 2. The 2026-11-27 case: after the restart the GPU is still on the old
#    package. verify-bound.ps1 re-marks the GPU and nothing else (not the
#    SD host or the Ethernet adapter, even when expected.json names them),
#    and with a user signed in tells them instead of restarting.
# 3. The same at the next boot: the retry is spent, it gives up and
#    removes its task.
# 4. Everything bound (one device on a newer package than expected): removes
#    its task, marks nothing.
# 5. Nobody signed in: restarts by itself.
# 7. The 2026-11-29 case: an audio device marked under one instance ID is
#    absent after the restart, and the two audio devices are present under
#    other IDs, one on the new package and one on the old. The check finds
#    both through expected.json's "match" list and re-marks the old one.
# 8. The dwcmshc service is back on the old image at the boot check: it
#    says so and logs a warning, and marks nothing for it.
# 9. The audio devices an older package left behind (2026-11-30, both
#    boards: "Microphone (4- Rockchip I2S Audio (WDM))"). The plan names the
#    non-present CSAUDIO\RK&CLTR instance a present one replaced on its SAI
#    and the present one under an old-style ID, and expected.json asks the
#    boot check for the clean-up. The boot check removes the non-present
#    instances that were replaced and their non-present endpoints, nothing
#    present, not a non-present endpoint of a present device and not an
#    instance on a SAI with no present one, and gives the two present
#    devices the endpoint name numbers 0 and 1; on a clean board it does
#    nothing.
# 6. -Live only, for a throwaway machine (CI): CHANGES IT. Sets up the
#    follow-up check with install-online.ps1's own functions in
#    %ProgramData%\RK3576\drivers for one present device made to look stale
#    and one absent device, checks the folder's ACL and the task, runs the
#    task as SYSTEM twice: the first run sets the device's reinstall bit and
#    leaves a sign-in notice (the runner's account counts as signed in),
#    the second gives up and removes both tasks. Before that, a made-up
#    kernel service (disabled, never started) gets a new ImagePath through
#    mark-reinstall.ps1 as SYSTEM (images.txt), and the boot check reads it
#    back with sc qc; after the ImagePath is set back, it reports it.
#    verify-bound.ps1's Set-NameIndex writes the endpoint name number on
#    that device and Get-PnpDeviceProperty reads it back.
#
# Copyright (c) 2026 Ga Hing Woo <gahing@gahingwoo.com>
# SPDX-License-Identifier: GPL-2.0-only

param([string]$Package, [switch]$Live)
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$tmp = Join-Path ([IO.Path]::GetTempPath()) ('rk3576-online-test-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
New-Item -ItemType Directory -Path $tmp | Out-Null
$fails = 0
function Check([bool]$ok, [string]$what) {
    if ($ok) { Write-Host "ok    $what" } else { Write-Host "FAIL  $what"; $script:fails++ }
}
function Write-Json($o, [string]$path) { ConvertTo-Json -InputObject $o -Depth 6 | Out-File -FilePath $path -Encoding utf8 }

$GPU = 'ACPI\RKCP7402\0'
$SAI = 'ACPI\RKCP3004\0'
$SD = 'ACPI\RKCPFE2C\0'
$ETH = 'ACPI\RKCP6543\0'
$CODEC = 'ACPI\RKCP8388\0'
$SAI1 = 'ACPI\RKCP3004\1'
$SDIO = 'ACPI\RKCPFE2D\0'

if ($Package) {
    $pkg = (Resolve-Path $Package).Path
    $board = 'tspi3m'
} else {
    $pkg = Join-Path $tmp 'pkg'
    $board = 'test'
    New-Item -ItemType Directory -Path (Join-Path $pkg 'boards') | Out-Null
    foreach ($f in 'install-online.ps1', 'mark-reinstall.ps1', 'verify-bound.ps1') { Copy-Item (Join-Path $here $f) $pkg }
    'ci-test' | Out-File (Join-Path $pkg 'VERSION.txt') -Encoding ascii
    $infs = [ordered]@{
        'maliwddm'   = @('ACPI\RKCP7402', '11/27/2026,7.11.32.717')
        'dwcmshc'    = @('ACPI\RKCPFE2C, ACPI\RKCPFE2D', '11/27/2026,1.0.40.0')
        'dwc_eqos'   = @('ACPI\RKCP6543', '11/27/2026,1.0.40.0')
        'rk3xi2sbus' = @('ACPI\RKCP3004', '11/27/2026,1.0.40.0')
        'es8323'     = @('ACPI\RKCP8388', '11/27/2026,1.0.40.0')
        'csaudiork3x' = @('CSAUDIO\RK&CLTR', '11/27/2026,1.0.0.6')
    }
    foreach ($d in $infs.Keys) {
        $dir = Join-Path $pkg "drivers\$d"
        New-Item -ItemType Directory -Path $dir | Out-Null
        @('[Version]', "DriverVer = $($infs[$d][1]) ; stamped", '[Manufacturer]', '%M% = Models, NTarm64',
          '[Models.NTarm64]', "%D% = Inst, $($infs[$d][0])",
          '[Inst.Services]', 'AddService = %Svc%, 2, Svc_Inst', '[Svc_Inst]', "ServiceBinary = %13%\$d.sys",
          '[Strings]', "Svc = `"$d`"") | Out-File (Join-Path $dir "$d.inf") -Encoding ascii
        "binary of $d" | Out-File (Join-Path $dir "$d.sys") -Encoding ascii
    }
    @($infs.Keys) | Out-File (Join-Path $pkg "boards\$board.txt") -Encoding ascii
}

# 1. The plan.
$old = @{ Inf = 'oem71.inf'; Date = '2020-01-01'; Version = '1.0.0.0' }
$newerPkg = @{ Inf = 'oem22.inf'; Date = '2099-01-01'; Version = '9.0.0.0' }
$fake = @(
    @{ Id = $GPU; Name = 'GPU'; Ids = @('ACPI\RKCP7402', '*RKCP7402'); Driver = $old },
    @{ Id = $SAI; Name = 'SAI'; Ids = @('ACPI\RKCP3004'); Driver = $null },
    @{ Id = $SD; Name = 'SD'; Ids = @('ACPI\RKCPFE2C'); Driver = $old },
    @{ Id = $ETH; Name = 'Ethernet'; Ids = @('ACPI\RKCP6543'); Driver = $old },
    @{ Id = $CODEC; Name = 'Codec'; Ids = @('ACPI\RKCP8388'); Driver = @{ Inf = 'oem9.inf'; Date = '2099-01-01'; Version = '9.0.0.0' } },
    @{ Id = $SAI1; Name = 'SAI 1'; Ids = @('ACPI\RKCP3004'); Present = $false; Driver = $old },
    @{ Id = $SDIO; Name = 'SDIO'; Ids = @('ACPI\RKCPFE2D'); Present = $false; Driver = $old },
    # Audio children on a newer package (not marked): a present one under
    # the SAI's base, the old one it replaced with an endpoint, and a
    # present one under an old-style ID on another SAI.
    @{ Id = 'CSAUDIO\RK&CLTR\27D50000'; Name = 'Audio'; Ids = @('CSAUDIO\RK&CLTR'); Parent = $SAI; Driver = $newerPkg },
    @{ Id = 'CSAUDIO\RK&CLTR\0'; Name = 'Audio'; Ids = @('CSAUDIO\RK&CLTR'); Present = $false; Parent = $SAI; Driver = $newerPkg },
    @{ Id = 'SWD\MMDEVAPI\{0.0.0.00000000}.{11111111-2222-3333-4444-555555555555}'; Name = 'Digital Output (2- Audio)'; Ids = @('MMDEVAPI\AudioEndpoints'); Present = $false; Parent = 'CSAUDIO\RK&CLTR\0'; Driver = $null },
    @{ Id = 'CSAUDIO\RK&CLTR\3&2186130&0&0'; Name = 'Audio'; Ids = @('CSAUDIO\RK&CLTR'); Parent = 'ACPI\RKCP3004\2'; Driver = $newerPkg }
)
Write-Json $fake (Join-Path $tmp 'fake.json')
$expPath = Join-Path $tmp 'expected.json'

# The dwcmshc service: its ImagePath in an older package of the same INF,
# and a DriverStore with the new package's copy and a decoy.
$mshc = @(Get-ChildItem (Join-Path $pkg 'drivers\dwcmshc') -Filter *.inf)[0]
$mshcSys = Join-Path $mshc.DirectoryName 'dwcmshc.sys'
$store = Join-Path $tmp 'store'
$newDir = Join-Path $store "$($mshc.Name)_arm64_1111222233334444"
$decoy = Join-Path $store "$($mshc.Name)_arm64_5555666677778888"
foreach ($dd in $newDir, $decoy) { New-Item -ItemType Directory -Path $dd | Out-Null; Copy-Item $mshc.FullName $dd }
Copy-Item $mshcSys $newDir
'another build' | Out-File (Join-Path $decoy 'dwcmshc.sys') -Encoding ascii
$newPath = Join-Path $newDir 'dwcmshc.sys'
$oldDir = Join-Path $tmp "oldstore\$($mshc.Name)_arm64_0000000000000000"
New-Item -ItemType Directory -Path $oldDir | Out-Null
$oldPath = Join-Path $oldDir 'dwcmshc.sys'
'the old build' | Out-File $oldPath -Encoding ascii
function Write-OldInf([string]$driverVer, [string[]]$extra = @()) {
    $l = @(Get-Content -LiteralPath $mshc.FullName) -replace '^(\s*DriverVer\s*=).*$', "`$1 $driverVer"
    @($l) + $extra | Set-Content -LiteralPath (Join-Path $oldDir $mshc.Name) -Encoding Unicode
}
Write-Json @{ dwcmshc = $oldPath } (Join-Path $tmp 'services.json')
function Invoke-Plan([string]$out) {
    # -Build: the Windows 11 drivers whatever the runner is (windows-2022 is
    # build 20348, which would take the Windows 10 ones).
    $r = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $pkg 'install-online.ps1') -Board $board -Plan `
        -FakeDevices (Join-Path $tmp 'fake.json') -FakeServices (Join-Path $tmp 'services.json') -FakeStore $store -ExpectedOut $out -Build 22631
    $script:prc = $LASTEXITCODE
    $r | ForEach-Object { Write-Host "  | $_" }
    $r
}

Write-OldInf '11/25/2020,1.0.1.0'
$o = Invoke-Plan $expPath
$rc = $prc
Check ($rc -eq 0) "plan exits 0 (got $rc)"
Check ([bool]($o | Where-Object { $_ -like '3 device(s) would be marked for reinstall (1 of them not present)*' })) 'plan marks 3 devices, 1 not present'
Check ([bool]($o | Where-Object { $_ -like "    $SAI1 *not present*: marked for reinstall (not present:*" })) 'the absent SAI bus is marked'
Check ([bool]($o | Where-Object { $_ -like "    $SDIO *not present*: not marked (SD/SDIO host*" })) 'the absent SDIO host is not marked'
Check ([bool]($o | Where-Object { $_ -like 'Follow-up check (would be set up): *rk3576-drivers-verify*' })) 'plan prints the follow-up line'
$exp = Get-Content -LiteralPath $expPath -Raw | ConvertFrom-Json
$ids = @($exp.devices | ForEach-Object { $_.id } | Sort-Object)
$want = (@($SAI, $GPU, $SAI1) | Sort-Object) -join ' '
Check (($ids -join ' ') -eq $want) "expected.json names the GPU and the two SAI buses only (got $($ids -join ' '))"
$a1 = $exp.devices | Where-Object { $_.id -eq $SAI1 }
Check ($a1.absent -eq $true) 'expected.json says the second SAI bus was absent'
Check (-not ($exp.devices | Where-Object { $_.id -eq $SAI }).PSObject.Properties['absent']) 'the present SAI bus is not called absent'

Write-Host '--- 1b. the dwcmshc service image'
Check ([bool]($o | Where-Object { $_ -like "dwcmshc: service dwcmshc: would point ImagePath at the new package's dwcmshc.sys: $newPath (now $oldPath,*" })) 'plan points dwcmshc at the new package copy'
Check ([bool]($o | Where-Object { $_ -like '1 service(s) would be pointed*' })) 'plan counts 1 service'
$sv = @($exp.services)
Check ($sv.Count -eq 1 -and $sv[0].service -eq 'dwcmshc' -and $sv[0].image -eq $newPath -and $sv[0].previous -eq $oldPath) "expected.json lists the dwcmshc image ($($sv | ConvertTo-Json -Compress))"
Write-OldInf '11/25/2020,1.0.1.0' @('[Extra]', 'Changed = 1')
$o2 = Invoke-Plan (Join-Path $tmp 'expected2.json')
Check ([bool]($o2 | Where-Object { $_ -like "dwcmshc: service dwcmshc: left on $oldPath*the INF changed beyond DriverVer*" })) 'an INF changed beyond DriverVer: left alone'
Check ([bool]($o2 | Where-Object { $_ -like '0 service(s) would be pointed*' })) 'and nothing pointed'
Check (@((Get-Content (Join-Path $tmp 'expected2.json') -Raw | ConvertFrom-Json).services).Count -eq 0) 'expected.json lists no service then'
Write-OldInf '01/01/2099,9.0.0.0'
$o3 = Invoke-Plan (Join-Path $tmp 'expected3.json')
Check ([bool]($o3 | Where-Object { $_ -like 'dwcmshc: service dwcmshc: up to date*' })) 'a newer package at ImagePath: up to date'
Write-OldInf '11/25/2020,1.0.1.0'
$mdirs = @($exp.match | ForEach-Object { $_.dir })
Check ($mdirs -contains 'csaudiork3x' -and $mdirs -contains 'rk3xi2sbus') "expected.json lists the staged INFs to match ($($mdirs -join ' '))"
Check (-not ($mdirs -contains 'dwcmshc')) 'expected.json does not list the SD host INF to match'
$g = $exp.devices | Where-Object { $_.id -eq $GPU }
$line = $o | Where-Object { $_ -like 'maliwddm: would stage *' } | Select-Object -First 1
Check ($g.dir -eq 'maliwddm' -and $line -like "*$($g.inf) (*") "the GPU expects maliwddm's INF ($($g.inf))"
$dv = ([DateTime]$g.date).ToString('MM/dd/yyyy') + ',' + $g.version
Check ($line -like "*($dv;*") "the GPU expects its package DriverVer ($dv; $line)"

# 2 to 5. The boot check, simulated.
$stDir = Join-Path $tmp 'state'
function Reset-State([int]$retries) {
    if (Test-Path $stDir) { Remove-Item -Recurse -Force $stDir }
    New-Item -ItemType Directory -Path $stDir | Out-Null
    Copy-Item (Join-Path $pkg 'verify-bound.ps1') $stDir
    Copy-Item (Join-Path $pkg 'mark-reinstall.ps1') $stDir
    # expected.json naming the SD host and the Ethernet adapter as well: the
    # boot check must not mark them whatever it says.
    $e = Get-Content -LiteralPath $expPath -Raw | ConvertFrom-Json
    $e.devices = @($e.devices) + @(
        [pscustomobject]@{ id = $SD; name = 'SD'; dir = 'dwcmshc'; inf = 'dwcmshc.inf'; date = '2026-11-27'; version = '1.0.40.0' },
        [pscustomobject]@{ id = $ETH; name = 'Ethernet'; dir = 'dwc_eqos'; inf = 'dwc_eqos.inf'; date = '2026-11-27'; version = '1.0.40.0' })
    Write-Json $e (Join-Path $stDir 'expected.json')
    "{ `"retries`": $retries, `"max`": 1 }" | Out-File (Join-Path $stDir 'state.json') -Encoding ascii
}
function Invoke-Verify($gpuBound, [string[]]$owners, $services = @{ dwcmshc = $newPath }, $pnp = $null) {
    $s = $exp.devices | Where-Object { $_.id -eq $SAI }
    $devs = [ordered]@{}
    $devs[$GPU] = $gpuBound
    $devs[$SAI] = @{ inf = 'oem90.inf'; date = $s.date; version = $s.version; problem = 0 }
    $devs[$SD] = @{ inf = 'oem3.inf'; date = '2020-01-01'; version = '1.0.0.0'; problem = 0 }
    $devs[$ETH] = @{ inf = 'oem4.inf'; date = '2020-01-01'; version = '1.0.0.0'; problem = 0 }
    $sj = @{ devices = $devs; owners = $owners; services = $services }
    if ($null -ne $pnp) { $sj['pnp'] = $pnp }
    Write-Json $sj (Join-Path $tmp 'sim.json')
    $r = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $stDir 'verify-bound.ps1') -Simulate (Join-Path $tmp 'sim.json')
    $script:vrc = $LASTEXITCODE
    $r | ForEach-Object { Write-Host "  | $_" }
    $r
}
function Has($out, [string]$pat) { [bool]($out | Where-Object { $_ -like $pat }) }
$stale = @{ inf = 'oem71.inf'; date = '2026-11-27'; version = '5.59.40.53'; problem = 0 }
$user = @('S-1-5-18', 'S-1-5-90-0-1', 'S-1-5-21-111-222-333-1001')
$nobody = @('S-1-5-18', 'S-1-5-19', 'S-1-5-20', 'S-1-5-90-0-1', 'S-1-5-96-0-0')

Write-Host '--- 2. the GPU kept its old package, a user is signed in'
Reset-State 0
$r = Invoke-Verify $stale $user
Check ($vrc -eq 0) "exits 0 (got $vrc)"
Check (Has $r "WOULD mark for reinstall: $GPU") 're-marks the GPU'
$rt = @(Get-Content (Join-Path $stDir 'reinstall.txt') | Where-Object { $_.Trim() })
Check (($rt -join ' ') -eq $GPU) "reinstall.txt is the GPU only (got $($rt -join ' '))"
Check (Has $r "$SD (dwcmshc):*not re-marked") 'the SD host is not re-marked'
Check (Has $r "$ETH (dwc_eqos):*not re-marked") 'the Ethernet adapter is not re-marked'
Check (Has $r "$SAI (rk3xi2sbus): done*") 'the SAI bus is done'
Check (Has $r "$SAI1 (rk3xi2sbus): absent, marked at the install; still absent*") 'the absent SAI bus is reported as absent and marked'
Check (Has $r "service dwcmshc (dwcmshc): done, BINARY_PATH_NAME $newPath") 'the dwcmshc service is on the new image'
Check (Has $r 'WOULD register task rk3576-drivers-restart-notice*') 'tells the user at sign-in'
Check (Has $r 'WOULD tell the signed-in users now') 'tells the signed-in user now'
Check (-not (Has $r 'WOULD restart*')) 'does not restart'
Check (-not (Has $r 'WOULD delete task rk3576-drivers-verify')) 'keeps its task'
Check ([int](Get-Content (Join-Path $stDir 'state.json') -Raw | ConvertFrom-Json).retries -eq 1) 'counts the retry'

Write-Host '--- 3. the next boot, still not bound'
$r = Invoke-Verify $stale $user
Check (Has $r 'giving up:*') 'gives up'
Check (-not (Has $r 'WOULD mark*')) 'marks nothing'
Check (Has $r 'WOULD delete task rk3576-drivers-verify') 'removes its task'
Check (Has $r 'WOULD delete task rk3576-drivers-restart-notice') 'removes the sign-in notice'

Write-Host '--- 4. everything bound, the GPU on a newer package than expected'
Reset-State 0
# A day after the package's own date: a fixed date stops being newer once the package is built later
# (every run from 2026-11-29 on failed here, so the rolling release kept an 11-28 package).
$newer = @{ inf = 'oem99.inf'; date = ([DateTime]$g.date).AddDays(1).ToString('yyyy-MM-dd'); version = $g.version; problem = 0 }
$r = Invoke-Verify $newer $user
Check (Has $r 'every device took its new driver') 'all done'
Check (-not (Has $r 'WOULD mark*')) 'marks nothing'
Check (Has $r 'WOULD delete task rk3576-drivers-verify') 'removes its task'

Write-Host '--- 5. the GPU kept its old package, nobody signed in'
Reset-State 0
$r = Invoke-Verify $stale $nobody
Check (Has $r "WOULD mark for reinstall: $GPU") 're-marks the GPU'
Check (Has $r 'WOULD restart in 60 seconds') 'restarts by itself'
Check (-not (Has $r 'WOULD register task rk3576-drivers-restart-notice*')) 'no sign-in notice'

Write-Host '--- 7. the audio devices came back under other instance IDs, one on its old package'
Reset-State 0
$am = @($exp.match | Where-Object { $_.dir -eq 'csaudiork3x' })[0]
$AUD0 = 'CSAUDIO\RK&CLTR\0'
$AUDA = 'CSAUDIO\RK&CLTR\27D40000'
$AUDB = 'CSAUDIO\RK&CLTR\27D50000'
$e = Get-Content -LiteralPath (Join-Path $stDir 'expected.json') -Raw | ConvertFrom-Json
$e.devices = @($e.devices) + @([pscustomobject]@{ id = $AUD0; name = 'Audio'; dir = 'csaudiork3x'; inf = $am.inf; date = $am.date; version = $am.version })
Write-Json $e (Join-Path $stDir 'expected.json')
$s = $exp.devices | Where-Object { $_.id -eq $SAI }
$devs = [ordered]@{}
$devs[$GPU] = @{ inf = 'oem99.inf'; date = $g.date; version = $g.version; problem = 0 }
$devs[$SAI] = @{ inf = 'oem90.inf'; date = $s.date; version = $s.version; problem = 0; ids = @('ACPI\RKCP3004') }
$devs[$AUDA] = @{ inf = 'oem91.inf'; date = $am.date; version = $am.version; problem = 0; ids = @('CSAUDIO\RK&CLTR') }
$devs[$AUDB] = @{ inf = 'oem44.inf'; date = '2026-11-20'; version = '1.0.0.5'; problem = 0; ids = @('CSAUDIO\RK&CLTR') }
$devs[$SD] = @{ inf = 'oem3.inf'; date = '2020-01-01'; version = '1.0.0.0'; problem = 0; ids = @('ACPI\RKCPFE2C') }
Write-Json @{ devices = $devs; owners = $user } (Join-Path $tmp 'sim.json')
$r = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $stDir 'verify-bound.ps1') -Simulate (Join-Path $tmp 'sim.json')
$r | ForEach-Object { Write-Host "  | $_" }
Check (Has $r "$AUD0 (csaudiork3x): absent*") 'the marked audio ID is absent'
Check (Has $r '2 other present device(s) matched*') 'finds the two audio devices by ID, nothing else'
Check (Has $r "$AUDA (csaudiork3x): done*") 'the audio device on the new package is done'
Check (Has $r "$AUDB (csaudiork3x):*NOT BOUND") 'the audio device on the old package is not bound'
Check (Has $r "WOULD mark for reinstall: $AUDB") 're-marks it'
$rt = @(Get-Content (Join-Path $stDir 'reinstall.txt') | Where-Object { $_.Trim() })
Check (($rt -join ' ') -eq $AUDB) "reinstall.txt is that audio device only (got $($rt -join ' '))"
Check (-not (Has $r 'every device took its new driver')) 'does not say every device took its new driver'

Write-Host '--- 8. the dwcmshc service is back on the old image'
Reset-State 0
$r = Invoke-Verify $newer $user @{ dwcmshc = $oldPath }
Check (Has $r "service dwcmshc (dwcmshc): BINARY_PATH_NAME is $oldPath, wants $newPath*") 'says the service is on the old image'
Check (Has $r 'WOULD log event (WARNING):*service(s) dwcmshc*') 'logs a warning'
Check (-not (Has $r 'WOULD mark*')) 'marks nothing'
$r = Invoke-Verify $newer $user @{}
Check (Has $r 'service dwcmshc (dwcmshc): not installed*') 'a missing service is reported'

Write-Host '--- 8b. sc qc doubles \SystemRoot\ on a boot-start driver'
# CM5-IO, Windows 11 23H2: dwcsdhc (BOOT_START) with ImagePath
# \SystemRoot\System32\DriverStore\... showed BINARY_PATH_NAME
# \SystemRoot\\SystemRoot\System32\..., on the image it was pointed at.
Reset-State 0
$rel = 'System32\DriverStore\FileRepository\dwcmshc.inf_arm64_1111222233334444\dwcmshc.sys'
$e = Get-Content -LiteralPath (Join-Path $stDir 'expected.json') -Raw | ConvertFrom-Json
foreach ($x in @($e.services)) { $x.image = "\SystemRoot\$rel" }
Write-Json $e (Join-Path $stDir 'expected.json')
foreach ($shown in "\SystemRoot\\SystemRoot\$rel", "\SystemRoot\$rel", $rel, "$env:SystemRoot\$rel") {
    $r = Invoke-Verify $newer $user @{ dwcmshc = $shown }
    Check (Has $r "service dwcmshc (dwcmshc): done, BINARY_PATH_NAME $shown") "BINARY_PATH_NAME $shown is the image it was pointed at"
    Check (-not (Has $r 'WOULD log event (WARNING):*service(s)*')) "and no warning for $shown"
}
$r = Invoke-Verify $newer $user @{ dwcmshc = "\SystemRoot\\SystemRoot\$($rel -replace '1111222233334444', '0000000000000000')" }
Check (Has $r 'service dwcmshc (dwcmshc): BINARY_PATH_NAME is *wants*') 'another package folder is still reported'

Write-Host '--- 9. the audio devices an older package left behind'
Check ([bool]($o | Where-Object { $_ -like 'audio: CSAUDIO\RK&CLTR\0 is not present, CSAUDIO\RK&CLTR\27D50000 replaced it on ACPI\RKCP3004\0: the boot check removes it and its 1 non-present endpoint(s)*' })) 'the plan names the replaced audio instance and its endpoint'
Check ([bool]($o | Where-Object { $_ -like 'audio: CSAUDIO\RK&CLTR\3&2186130&0&0 has an instance ID from before*' })) 'the plan names the present one under an old-style ID'
Check (-not ($o | Where-Object { $_ -like 'audio: CSAUDIO\RK&CLTR\27D50000*' })) 'the plan leaves the new one alone'
Check ($exp.audio -eq $true) 'expected.json asks for the audio clean-up'
Check ([bool]($o | Where-Object { $_ -like 'Follow-up check (would be set up): *removes the audio devices an older package left behind*' })) 'the follow-up line says so'
$A = 'CSAUDIO\RK&CLTR\'
$E = 'SWD\MMDEVAPI\{0.0.0.00000000}.'
$pnp = @(
    @{ id = "${A}2A610000"; present = $true; parent = $SAI1; index = 3 },
    @{ id = "${A}27D50000"; present = $true; parent = $SAI; index = 4 },
    @{ id = "${A}3&2186130&0&0"; present = $false; parent = $SAI1; index = 0 },
    @{ id = "${A}3&1FED4802&0&0"; present = $false; parent = $SAI; index = 2 },
    @{ id = "${A}9"; present = $false; parent = 'ACPI\RKCP3004\7' },
    @{ id = "${E}{0AA977BC}"; present = $false; parent = "${A}3&2186130&0&0" },
    @{ id = "${E}{5186EC7A}"; present = $false; parent = "${A}3&1fed4802&0&0" },
    @{ id = "${E}{12C42CAA}"; present = $false; parent = "${A}2A610000" },
    @{ id = "${E}{B0C61678}"; present = $false; parent = 'USB\VID_2C7C&PID_0125&MI_05\6&3679e751&0&0005' },
    @{ id = "${E}{11444085}"; present = $true; parent = "${A}27D50000"; name = 'Digital Output (5- Rockchip I2S Audio (WDM))' }
)
Reset-State 0
$r = Invoke-Verify $newer $user @{ dwcmshc = $newPath } $pnp
foreach ($x in "${E}{0AA977BC}", "${E}{5186EC7A}", "${A}3&2186130&0&0", "${A}3&1FED4802&0&0") {
    Check (Has $r "WOULD remove-device $x (not present,*") "removes $x"
}
foreach ($x in "${A}2A610000", "${A}27D50000", "${A}9", "${E}{12C42CAA}", "${E}{B0C61678}", "${E}{11444085}") {
    Check (-not (Has $r "WOULD remove-device $x *")) "does not remove $x"
}
Check (@($r | Where-Object { $_ -like 'WOULD remove-device *' }).Count -eq 4) 'removes four devices, no more'
Check (Has $r "WOULD set the endpoint name number of ${A}2A610000 from 3 to 0 *") 'the microphone SAI gets number 0'
Check (Has $r "WOULD set the endpoint name number of ${A}27D50000 from 4 to 1 *") 'the HDMI SAI gets number 1'
Check (Has $r "audio: endpoint Digital Output (5- Rockchip I2S Audio (WDM)) *") 'logs the present endpoint names'
Check (Has $r 'every device took its new driver') 'the driver check is unaffected'
$clean = @(
    @{ id = "${A}2A610000"; present = $true; parent = $SAI1; index = 0 },
    @{ id = "${A}27D50000"; present = $true; parent = $SAI; index = 1 },
    @{ id = "${E}{12C42CAA}"; present = $false; parent = "${A}2A610000" }
)
Reset-State 0
$r = Invoke-Verify $newer $user @{ dwcmshc = $newPath } $clean
Check (Has $r 'audio: 2 present, 0 not present; 0 left behind*') 'a clean board: nothing left behind'
Check (-not (Has $r 'WOULD remove-device*') -and -not (Has $r 'WOULD set the endpoint name number*')) 'and nothing changed'

function Invoke-Live {
    $here = $pkg
    $src = Join-Path $pkg 'install-online.ps1'
    $tok = $null; $err = $null
    $ast = [System.Management.Automation.Language.Parser]::ParseFile($src, [ref]$tok, [ref]$err)
    $want = 'Test-Newer', 'Get-Expected', 'Set-AdminOnly', 'Register-Followup', 'Native', 'Invoke-MarkTask', 'Get-ServiceImage'
    foreach ($f in $ast.FindAll({ $args[0] -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
        if ($want -contains $f.Name) { Invoke-Expression $f.Extent.Text }
    }
    $Sys = Join-Path $env:SystemRoot 'System32'
    $FakeServices = $null
    $FakeStore = $null
    $state = Join-Path $env:ProgramData 'RK3576\drivers'
    $VerifyTask = 'rk3576-drivers-verify'
    $pkgVer = 'live-test'
    $Board = 'test'
    $dev = Get-PnpDevice -PresentOnly | Where-Object {
        $_.InstanceId -like 'ROOT\*' -and (Get-PnpDeviceProperty -InstanceId $_.InstanceId -KeyName DEVPKEY_Device_DriverInfPath -ErrorAction SilentlyContinue).Data
    } | Select-Object -First 1
    Check ([bool]$dev) "a present device with a driver ($($dev.InstanceId))"
    $absent = 'ACPI\RKCP9999\0'
    $mark = New-Object System.Collections.ArrayList
    [void]$mark.Add($dev.InstanceId); [void]$mark.Add($absent)
    $expect = @{}
    $expect[$dev.InstanceId] = [pscustomobject]@{ Id = $dev.InstanceId; Name = 'stale'; Dir = 'livetest'; Inf = 'livetest.inf'; Date = (Get-Date '2099-01-01'); Version = [version]'1.0.0.0' }
    $expect[$absent] = [pscustomobject]@{ Id = $absent; Name = 'absent'; Dir = 'livetest'; Inf = 'livetest.inf'; Date = (Get-Date '2099-01-01'); Version = [version]'1.0.0.0' }
    $script:absent = @{}
    $script:absent[$absent] = $true

    # A service image set as SYSTEM through images.txt, as install-online.ps1 does.
    $svc = 'rk3576-livetest'
    $lw = Join-Path $env:SystemRoot ('Temp\rk3576-livetest-' + [guid]::NewGuid().ToString('N').Substring(0, 8))
    New-Item -ItemType Directory -Path (Join-Path $lw 'store') | Out-Null
    $oldImg = Join-Path $lw 'old.sys'
    $newImg = Join-Path $lw 'store\rk3576-livetest.sys'
    'new' | Out-File $newImg -Encoding ascii
    & sc.exe create $svc type= kernel start= disabled binPath= $oldImg | Out-Host
    Check ($LASTEXITCODE -eq 0) "made the service $svc"
    # sc stores a drive path as \??\C:\...: compare against what it stored.
    $oldStored = Get-ServiceImage $svc
    Copy-Item (Join-Path $pkg 'mark-reinstall.ps1') $lw
    "$svc`t$newImg" | Out-File (Join-Path $lw 'images.txt') -Encoding ascii
    $ml = Invoke-MarkTask $lw
    $ml | ForEach-Object { Write-Host "  | $_" }
    Check ([bool]($ml | Where-Object { $_ -like "$svc  ImagePath $oldStored -> $newImg" })) 'mark-reinstall.ps1 set the ImagePath as SYSTEM'
    Check ((Get-ServiceImage $svc) -eq $newImg) 'Get-ServiceImage reads it back'
    $kind = (Get-Item -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Services\$svc").GetValueKind('ImagePath')
    Check ($kind -eq 'ExpandString') "it is REG_EXPAND_SZ ($kind)"
    $script:svcExpect = @([ordered]@{ service = $svc; dir = 'livetest'; inf = 'livetest.inf'; image = $newImg; previous = $oldImg; date = '2099-01-01'; version = '1.0.0.0' })
    Register-Followup
    $le = Get-Content -LiteralPath (Join-Path $state 'expected.json') -Raw | ConvertFrom-Json
    Check ((@($le.services).Count -eq 1) -and ($le.devices | Where-Object { $_.id -eq $absent }).absent) 'expected.json has the service and the absent device'

    $acl = Get-Acl -LiteralPath $state
    $sids = @($acl.Access | ForEach-Object { $_.IdentityReference.Translate([System.Security.Principal.SecurityIdentifier]).Value } | Sort-Object -Unique)
    Check ($acl.AreAccessRulesProtected) 'the folder does not inherit'
    Check (($sids -join ' ') -eq 'S-1-5-18 S-1-5-32-544 S-1-5-32-545') "the folder grants SYSTEM, Administrators, Users only (got $($sids -join ' '))"
    $users = @($acl.Access | Where-Object { $_.IdentityReference.Translate([System.Security.Principal.SecurityIdentifier]).Value -eq 'S-1-5-32-545' })
    Check (-not ($users | Where-Object { $_.FileSystemRights -band [System.Security.AccessControl.FileSystemRights]'WriteData, AppendData, Delete' })) 'Users may not write'
    Check ($acl.GetOwner([System.Security.Principal.SecurityIdentifier]).Value -eq 'S-1-5-32-544') 'Administrators own it'
    foreach ($f in 'verify-bound.ps1', 'mark-reinstall.ps1', 'expected.json', 'state.json') { Check (Test-Path (Join-Path $state $f)) "$f is in it" }
    $t = Get-ScheduledTask -TaskName $VerifyTask
    Check ($t.Principal.UserId -match 'SYSTEM') "the task runs as SYSTEM ($($t.Principal.UserId))"
    Check ($t.Triggers[0].CimClass.CimClassName -eq 'MSFT_TaskBootTrigger' -and $t.Triggers[0].Delay -eq 'PT2M') "it starts 2 minutes after boot ($($t.Triggers[0].CimClass.CimClassName) $($t.Triggers[0].Delay))"

    function Start-Verify {
        $l = Join-Path $state 'verify-bound.log'
        $before = if (Test-Path $l) { @(Get-Content $l).Count } else { 0 }
        Start-ScheduledTask -TaskName $VerifyTask
        for ($n = 0; $n -lt 300; $n++) {
            Start-Sleep -Seconds 2
            if ((Test-Path $l) -and @(Get-Content $l).Count -gt $before -and (Get-ScheduledTask -TaskName $VerifyTask -ErrorAction SilentlyContinue).State -ne 'Running') { break }
        }
        $r = @(Get-Content $l | Select-Object -Skip $before)
        $r | ForEach-Object { Write-Host "  | $_" }
        $r
    }
    Write-Host '--- 6a. live, first boot check'
    $r = Start-Verify
    Check (Has $r "$($dev.InstanceId) (livetest):*NOT BOUND") 'the stale device is not bound'
    Check (Has $r "$absent (livetest): absent, marked at the install*") 'the absent device is skipped, said to be marked'
    Check (Has $r "service $svc (livetest): done, BINARY_PATH_NAME $newImg") 'sc qc shows the new image'
    Check (Has $r "  $($dev.InstanceId)  ConfigFlags*") 'mark-reinstall.ps1 ran as SYSTEM'
    $cf = [int](Get-ItemProperty -LiteralPath "HKLM:\SYSTEM\CurrentControlSet\Enum\$($dev.InstanceId)" -Name ConfigFlags).ConfigFlags
    Check ([bool]($cf -band 0x20)) ('the reinstall bit is set (0x{0:x8})' -f $cf)
    Check (Has $r 'a user is signed in*') 'the runner account counts as signed in'
    Check (-not (Has $r '*failed:*')) 'no step failed'
    $nt = Get-ScheduledTask -TaskName 'rk3576-drivers-restart-notice' -ErrorAction SilentlyContinue
    Check ($nt -and $nt.Principal.GroupId -match 'S-1-5-32-545|Users') "the sign-in notice is for Users ($($nt.Principal.GroupId))"
    Check ([bool](Get-ScheduledTask -TaskName $VerifyTask -ErrorAction SilentlyContinue)) 'the task stays for the next boot'
    $ev = Get-EventLog -LogName Application -Source 'RK3576-drivers' -Newest 1 -ErrorAction SilentlyContinue
    Check ($ev -and $ev.Message -like '*marked again*') 'the Application log has it'
    Write-Host '--- 6b. live, second boot check, the service set back'
    & sc.exe config $svc binPath= $oldImg | Out-Host
    $r = Start-Verify
    Check (Has $r "service $svc (livetest): BINARY_PATH_NAME is $oldStored, wants $newImg*") 'reports the service off its image'
    Check (Has $r 'giving up:*') 'gives up'
    Check (-not (Get-ScheduledTask -TaskName $VerifyTask -ErrorAction SilentlyContinue)) 'the task is gone'
    Check (-not (Get-ScheduledTask -TaskName 'rk3576-drivers-restart-notice' -ErrorAction SilentlyContinue)) 'the sign-in notice is gone'
    & sc.exe delete $svc | Out-Null
    Remove-Item -Recurse -Force $lw -ErrorAction SilentlyContinue

    Write-Host '--- 6c. live, the endpoint name number'
    $vb = [System.Management.Automation.Language.Parser]::ParseFile((Join-Path $pkg 'verify-bound.ps1'), [ref]$tok, [ref]$err)
    foreach ($f in $vb.FindAll({ $args[0] -is [System.Management.Automation.Language.FunctionDefinitionAst] }, $true)) {
        if ($f.Name -eq 'Set-NameIndex') { Invoke-Expression $f.Extent.Text }
    }
    $nk = '{B3F8FA53-0004-438E-9003-51A46E139BFC} 7'
    foreach ($v in 5, 0) {
        Set-NameIndex $dev.InstanceId $v
        $p = Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName $nk
        Check ($p.Type -eq 'UInt32' -and [int]$p.Data -eq $v) "Set-NameIndex $v on $($dev.InstanceId) reads back ($($p.Type) $($p.Data))"
    }
}
if ($Live) { Invoke-Live }

Remove-Item -Recurse -Force $tmp
if ($fails) { Write-Host "$fails check(s) failed."; exit 1 }
Write-Host 'all checks passed'
exit 0
