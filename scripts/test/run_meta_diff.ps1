param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$Profile = 'V3test',
  [int]$WaitSeconds = 10
)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$log = Join-Path $bin 'logs\mo_interface.log'
if (Test-Path -LiteralPath $log) {
  Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_metadiff_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force
}
$env:MO2_META_RUST = 'compare'
$env:MO2_RUST_REFRESHER = '1'
$p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') `
  -ArgumentList ('-p ' + $Profile) -WorkingDirectory $bin -PassThru
Start-Sleep -Seconds $WaitSeconds
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
Start-Sleep -Milliseconds 500
if (-not (Test-Path -LiteralPath $log)) { Write-Output 'META_DIFF_FAIL no log'; exit 1 }
$lines = Select-String -LiteralPath $log -Pattern 'meta\.ini Rust path|mismatch #|compare mismatches='
foreach ($l in $lines) { Write-Output $l.Line }
$summary = $lines | Where-Object { $_.Line -match 'compare mismatches=' } | Select-Object -Last 1
$mode = $lines | Where-Object { $_.Line -match 'mode=2' } | Select-Object -First 1
if (-not $mode -or -not $summary -or $summary.Line -notmatch 'compare mismatches=0' -or
    ($lines | Where-Object { $_.Line -match 'mismatch #' }).Count -gt 0) {
  Write-Output 'META_DIFF_FAIL'
  exit 1
}
Write-Output ($summary.Line.Trim() + ' META_DIFF_PASS')
