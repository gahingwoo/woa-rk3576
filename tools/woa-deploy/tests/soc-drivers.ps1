# The RK3588 rule of tools/woa-deploy/soc-drivers.cmd, run by cmd.exe in its
# /plan mode on a made-up woa-drivers folder: on RK3588 dwcmshc and rk3xspi
# are left out (worproject's dwcmshc and rk3xi2sbus serve RKCPFE2C and
# RKCP3003 there), on RK3576 nothing is. CI runs this on a Windows runner
# (.github/workflows/ci.yml, deploy-size). Windows PowerShell 5.1 or 7.
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot '..\soc-drivers.cmd'
$drv = Join-Path ([IO.Path]::GetTempPath()) ("socdrv-" + [guid]::NewGuid())
$names = 'dwcsdhc', 'dwcmshc', 'rk3xgpio', 'rk3xi2c', 'rk3xspi', 'pl330dma', 'dwc_eqos', 'rk3576-null'
foreach ($n in $names) { New-Item -ItemType Directory -Force -Path (Join-Path $drv $n) | Out-Null }
$cases = @(
    # processor name,                   soc,      skipped
    @('Rockchip RK3588',                'RK3588', @('dwcmshc', 'rk3xspi')),
    @('Rockchip RK3588S',               'RK3588', @('dwcmshc', 'rk3xspi')),
    @('rockchip rk3588 variant',        'RK3588', @('dwcmshc', 'rk3xspi')),
    @('Rockchip RK3576',                'other',  @()),
    @('Rockchip RK3566 (Cortex-A55)',   'other',  @()),
    @('',                               'other',  @())
)
$fail = 0
try {
    foreach ($c in $cases) {
        # The name has spaces: through the environment, not cmd's quoting.
        $env:WOA_PLAN_CPU = $c[0]
        $out = & cmd.exe /d /c "`"$script`" /plan $drv" 2>&1
        $rc = $LASTEXITCODE
        $soc = ($out | Where-Object { $_ -match '^soc=' }) -replace '^soc=', ''
        $skip = @($out | Where-Object { $_ -match '^skip ' } | ForEach-Object { ($_ -replace '^skip ', '').Trim() } | Sort-Object)
        $add = @($out | Where-Object { $_ -match '^add ' } | ForEach-Object { ($_ -replace '^add ', '').Trim() })
        $wantSkip = @($c[2] | Sort-Object)
        $ok = ($rc -eq 0) -and ($soc -eq $c[1]) -and ((@($skip) -join ',') -eq (@($wantSkip) -join ',')) -and
              (($add.Count + $skip.Count) -eq $names.Count)
        $tag = if ($ok) { 'ok  ' } else { 'FAIL'; $fail++ }
        Write-Host ("{0} '{1}': soc={2} skip={3} add={4} rc={5}" -f $tag, $c[0], $soc, ($skip -join ','), $add.Count, $rc)
        if (-not $ok) { $out | Out-Host }
    }
} finally {
    Remove-Item -Recurse -Force $drv
}
if ($fail) { Write-Host "$fail case(s) failed"; exit 1 }
Write-Host 'soc-drivers.cmd: all cases pass'
exit 0
