param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$Profile = 'V3test',
  [int]$WaitSeconds = 10,
  [string]$InputLog = ''
)
$ErrorActionPreference = 'Continue'
if ($InputLog) {
  if (-not (Test-Path -LiteralPath $InputLog)) {
    Write-Output 'ENV_DIFF_FAIL missing InputLog'
    exit 1
  }
  $targetLog = $InputLog
} else {
  if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
  $bin = Join-Path $BuildRoot 'mo2\install\bin'
  $log = Join-Path $bin 'logs\mo_interface.log'
  if (Test-Path -LiteralPath $log) {
    Move-Item -LiteralPath $log -Destination (Join-Path $bin ('logs\prev_envdiff_' + (Get-Date -Format 'HHmmssfff') + '.log')) -Force
  }
  $env:MO2_ENV_RUST = 'compare'
  $env:MO2_RUST_REFRESHER = '1'
  $p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') `
    -ArgumentList ('-p ' + $Profile) -WorkingDirectory $bin -PassThru
  Start-Sleep -Seconds $WaitSeconds
  if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
  Start-Sleep -Milliseconds 500
  if (-not (Test-Path -LiteralPath $log)) { Write-Output 'ENV_DIFF_FAIL no log'; exit 1 }
  $targetLog = $log
}

$lines = @(Select-String -LiteralPath $targetLog -Pattern 'env cmdline Rust path|mismatch')
foreach ($l in $lines) { Write-Output $l.Line }
# Regex 'C\+\+' must be escaped: bare '++' threw OperationStopped under Continue
# and made $errors null, hiding real mismatches from the gate.
$errors = @($lines | Where-Object { $_.Line -match 'sample mismatch|Rust/C\+\+ mismatch:' })
$mode = @($lines | Where-Object { $_.Line -match 'mode=2' })
$summaries = @($lines | Where-Object { $_.Line -match 'compare mismatches=' })
if ($errors.Count -gt 0 -or $mode.Count -eq 0 -or $summaries.Count -eq 0 -or
    ($summaries | Where-Object { $_.Line -notmatch 'compare mismatches=0' }).Count -gt 0) {
  Write-Output 'ENV_DIFF_FAIL'
  exit 1
}
Write-Output ('ENV_DIFF_PASS summary_lines=' + $summaries.Count)
