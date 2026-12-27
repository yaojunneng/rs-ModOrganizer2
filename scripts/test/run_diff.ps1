param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$Python = 'C:\Program Files\PyManager\python.exe',
  [string]$Profile = 'V3test',
  [int]$Threads = 16,
  [int]$Repeat = 1,
  [switch]$UpdateBaseline,
  [switch]$SkipBinary
)
$ErrorActionPreference = 'Stop'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not (Test-Path -LiteralPath $Python)) { $Python = 'python' }
$harness = Join-Path $PSScriptRoot 'diff_harness.py'
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$art = Join-Path $BuildRoot 'diff'
$baselines = Join-Path $repo 'docs\diff-baselines'
New-Item -ItemType Directory -Force -Path $art | Out-Null
New-Item -ItemType Directory -Force -Path $baselines | Out-Null

$manifest = Join-Path $art 'v3test_manifest.tsv'
$textOut  = Join-Path $art 'v3test_report.txt'
$binOut   = Join-Path $art 'v3test_report.bin'
$textSnap = Join-Path $art 'snap_mo2core_text.json'
$binSnap  = Join-Path $art 'snap_mo2core_binary.json'
$cli      = Join-Path $repo 'rust\mo2core\target\release\mo2core_cli.exe'
$dll      = Join-Path $bin 'mo2core.dll'

Write-Output '=== [1/4] manifest ==='
& $Python $harness manifest --bin $bin --profile $Profile --out $manifest
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Output '=== [2/4] mo2core-text snapshot ==='
& $Python $harness snapshot --kind mo2core-text --manifest $manifest --cli $cli --out $textOut --out-snapshot $textSnap --threads $Threads --repeat $Repeat --label current
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

if (-not $SkipBinary) {
  Write-Output '=== [3/4] mo2core-binary snapshot ==='
  & $Python $harness snapshot --kind mo2core-binary --manifest $manifest --dll $dll --out $binOut --out-snapshot $binSnap --threads $Threads --label current
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$targets = @(
  @{ Snap = $textSnap; Base = Join-Path $baselines 'mo2core-v3test-text.json' },
  @{ Snap = $binSnap;  Base = Join-Path $baselines 'mo2core-v3test-binary.json' }
)

$failed = 0
Write-Output '=== [4/4] baseline comparison ==='
foreach ($t in $targets) {
  if (-not (Test-Path -LiteralPath $t.Snap)) { continue }
  if ($UpdateBaseline -or -not (Test-Path -LiteralPath $t.Base)) {
    & $Python $harness baseline --snapshot $t.Snap --out $t.Base
    if ($LASTEXITCODE -ne 0) { $failed++ }
    continue
  }
  & $Python $harness check --baseline $t.Base --snapshot $t.Snap
  if ($LASTEXITCODE -ne 0) { $failed++ }
}
if ($failed -gt 0) { Write-Output "DIFF_FAIL count=$failed"; exit 1 }
Write-Output 'DIFF_PASS'
