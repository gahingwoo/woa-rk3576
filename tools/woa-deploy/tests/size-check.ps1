# The eMMC size decision of deploy-windows.cmd, run by cmd.exe on made-up
# byte counts: "deploy-windows.cmd /sizecheck <bytes> [<min GB>]" prints GB=<n> and
# exits 0 when the size would be taken. CI runs this on a Windows runner
# (.github/workflows/ci.yml, deploy-size). Windows PowerShell 5.1 or 7.
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot '..\deploy-windows.cmd'
$cases = @(
    # bytes,            taken,  GB
    @('31272730624',    $true,  31),   # the CM5-IO's 32 GB part
    @('62008590336',    $true,  62),   # the TaishanPi 3M's 64 GB part
    @('125069950976',   $true,  125),  # a 128 GB part: 12 digits, more than set /a holds
    @('124554051584',   $true,  124),
    @('28000000000',    $true,  28),   # the minimum
    @('256060514304',   $true,  256),  # a 256 GB part: no upper bound
    @('1000204886016',  $true,  1000),
    @('27999999999',    $false, 27),
    @('15634268160',    $false, 15),   # a 16 GB part
    @('16777216',       $false, $null),# the SPI NOR flash
    @('999999999',      $false, $null),
    @('99999999999999999', $false, $null), # 17 digits
    @('0031272730624',  $false, $null),
    @('31272730624x',   $false, $null),
    @('',               $false, $null),
    # TaishanPi 1M (RK3566): deploy-windows.cmd passes a 14 GB minimum
    @('15634268160',    $true,  15, 14),   # its 16 GB part
    @('14000000000',    $true,  14, 14),
    @('13999999999',    $false, 13, 14)
)
$fail = 0
foreach ($c in $cases) {
    $min = if ($c.Count -gt 3) { " $($c[3])" } else { '' }
    $out = & cmd.exe /d /c "`"$script`" /sizecheck $($c[0])$min" 2>&1
    $rc = $LASTEXITCODE
    $gb = ($out | Where-Object { $_ -match '^GB=' } | Select-Object -First 1) -replace '^GB=', ''
    $okRc = ($rc -eq 0) -eq $c[1]
    $okGb = ($null -eq $c[2]) -or ($gb -eq [string]$c[2])
    $mark = if ($okRc -and $okGb) { 'ok  ' } else { $fail++; 'FAIL' }
    Write-Host ("{0} {1,-20} exit {2} GB={3} (want {4}, GB {5})" -f $mark, "'$($c[0])'", $rc, $gb, $(if ($c[1]) { 'taken' } else { 'refused' }), $c[2])
}
if ($fail) { Write-Host "$fail case(s) failed"; exit 1 }
Write-Host 'all cases pass'
exit 0
