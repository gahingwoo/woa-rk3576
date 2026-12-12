# The TaishanPi 1M (RK3566) Wi-Fi, firmware and branch-driver step of
# deploy-windows.cmd ("/extras3566 <W:> <build> [/branch-drivers]"), and its
# driver list step ("/drivers3566 <W:> <build>"), run by cmd.exe on a
# made-up stick and target, each a subst drive. No DISM runs: the stick has
# no driver folder, no bcmwlwifi and no woa-drivers-branch. CI runs this on
# a Windows runner (.github/workflows/ci.yml, deploy-size).
$ErrorActionPreference = 'Stop'
$root = Join-Path ([IO.Path]::GetTempPath()) ("extras3566-" + [guid]::NewGuid().ToString('N').Substring(0, 8))
$stick = Join-Path $root 'stick'
$target = Join-Path $root 'target'
New-Item -ItemType Directory -Force -Path (Join-Path $stick 'woa-deploy'), (Join-Path $target 'Windows\System32') | Out-Null
Copy-Item (Join-Path $PSScriptRoot '..\deploy-windows.cmd') (Join-Path $stick 'woa-deploy')
$fw = 'brcmfmac43430-sdio.bin', 'brcmfmac43430-sdio.clm_blob', 'brcmfmac43430-sdio.txt', 'BCM43430A1.hcd'

$free = [char[]](70..90) | Where-Object { -not (Test-Path "$($_):\") }
$S = "$($free[-1]):"; $T = "$($free[-2]):"
subst $S $stick; subst $T $target
$fail = 0
function Check([string]$what, [bool]$ok) {
    if ($ok) { Write-Host "ok   $what" } else { Write-Host "FAIL $what"; $script:fail++ }
}
function Run([string]$a, [string]$step = '/extras3566') {
    $o = & cmd.exe /d /c "$S\woa-deploy\deploy-windows.cmd $step $T $a" 2>&1
    $script:rc = $LASTEXITCODE
    $o | ForEach-Object { Write-Host "   | $_" }
    return ($o -join "`n")
}
try {
    # No firmware on the stick: say how to get it, copy nothing, exit 0.
    $o = Run '26100'
    Check 'no firmware: exit 0' ($rc -eq 0)
    Check 'no firmware: names install-firmware.ps1 -Chip 43430' ($o -like '*install-firmware.ps1 -Chip 43430*')
    Check 'no firmware: says 0 of 4' ($o -like '*has 0 of 4 files*')
    Check 'no bcmwlwifi on the stick: said' ($o -like '*no Wi-Fi driver*')
    Check 'no firmware: nothing copied' (-not (Test-Path (Join-Path $target 'Windows\System32\drivers\brcm\BCM43430A1.hcd')))

    # Three of four files: not enough, nothing copied.
    New-Item -ItemType Directory -Force -Path (Join-Path $stick 'woa-firmware\brcm') | Out-Null
    foreach ($f in $fw[0..2]) { Set-Content (Join-Path $stick "woa-firmware\brcm\$f") $f }
    $o = Run '26100'
    Check 'three files: says 3 of 4' ($o -like '*has 3 of 4 files*')
    Check 'three files: nothing copied' (-not (Test-Path (Join-Path $target 'Windows\System32\drivers\brcm')))

    # All four: copied into System32\drivers\brcm.
    Set-Content (Join-Path $stick "woa-firmware\brcm\$($fw[3])") $fw[3]
    $o = Run '26100'
    Check 'four files: exit 0' ($rc -eq 0)
    foreach ($f in $fw) {
        Check "four files: $f copied" (Test-Path (Join-Path $target "Windows\System32\drivers\brcm\$f"))
    }

    # Windows 10: no Wi-Fi driver on the stick for it.
    $o = Run '19045'
    Check 'build 19045: Wi-Fi skipped' ($o -like '*No Wi-Fi driver on this stick for build 19045*')

    # /branch-drivers without the folder: said, exit 0; without the switch: silent.
    $o = Run '26100 /branch-drivers'
    Check '/branch-drivers, no folder: exit 0' ($rc -eq 0)
    Check '/branch-drivers, no folder: said' ($o -like '*there is no woa-drivers-branch*')
    $o = Run '26100'
    Check 'no switch: branch drivers not mentioned' ($o -notlike '*branch*')

    # The driver list: none on the stick, a clear stop.
    $o = Run '26100' '/drivers3566'
    Check 'no driver list: exit 1' ($rc -eq 1)
    Check 'no driver list: said' ($o -like '*No woa-drivers-rk3566\tspi1m-drivers.txt*')

    # A list: each line is taken by the target's build, a missing folder is
    # named and skipped; the brightness tool goes to woa-tools.
    $rk = Join-Path $stick 'woa-drivers-rk3566'
    New-Item -ItemType Directory -Force -Path (Join-Path $rk 'gp7101') | Out-Null
    Set-Content (Join-Path $rk 'tspi1m-drivers.txt') '# comment', 'dwc_eqos 22000 99999', 'dwc_eqos10 0 21999' -Encoding ascii
    Set-Content (Join-Path $rk 'gp7101\brightness.ps1') 'x'
    $o = Run '26100' '/drivers3566'
    Check 'list, 26100: exit 0' ($rc -eq 0)
    Check 'list, 26100: dwc_eqos named' ($o -like '*dwc_eqos is not on this stick*')
    Check 'list, 26100: no dwc_eqos10' ($o -notlike '*dwc_eqos10*')
    Check 'list, 26100: no comment line' ($o -notlike '*comment*')
    Check 'list, 26100: brightness.ps1 copied' (Test-Path (Join-Path $target 'woa-tools\brightness.ps1'))
    $o = Run '19045' '/drivers3566'
    Check 'list, 19045: exit 0' ($rc -eq 0)
    Check 'list, 19045: dwc_eqos10 named' ($o -like '*dwc_eqos10 is not on this stick*')
    Check 'list, 19045: no dwc_eqos' ($o -notlike '*  dwc_eqos is not*')
} finally {
    subst $S /d; subst $T /d
    Remove-Item -Recurse -Force $root
}
if ($fail) { Write-Host "$fail check(s) failed"; exit 1 }
Write-Host 'all extras3566 checks passed'
