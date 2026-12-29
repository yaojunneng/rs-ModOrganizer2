param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [switch]$SkipCargoTest,
  [switch]$SkipGuiProbe,
  [switch]$SkipVfsProbe
)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
$env:MO2_BUILD_ROOT = $BuildRoot
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$art = Join-Path $BuildRoot 'diff'
New-Item -ItemType Directory -Force -Path $art | Out-Null
$report = Join-Path $art ('release_gate_' + (Get-Date -Format 'yyyyMMdd_HHmmss') + '.txt')
$logLines = New-Object 'System.Collections.Generic.List[string]'

function Record($name, $ok, $detail) {
  $status = if ($ok) { 'PASS' } else { 'FAIL' }
  $line = '[' + $status + '] ' + $name + ' :: ' + $detail
  $script:logLines.Add($line)
  Write-Host $line
  return $ok
}

$running = Get-Process -Name 'ModOrganizer' -ErrorAction SilentlyContinue
if ($running) {
  Write-Output 'GATE_ABORT: ModOrganizer.exe is running; close it first to avoid DLL locks and probe interference.'
  exit 2
}

Write-Output '=== GATE 1: build root hygiene ==='
$hygieneOk = $true
foreach ($f in @('ModOrganizer.exe','mo2core.dll','usvfs_x64.dll','profiles\V3test\modlist.txt')) {
  $p = Join-Path $bin $f
  $exists = Test-Path -LiteralPath $p
  if (-not $exists) { $hygieneOk = $false }
  $h = if ($exists) { (Get-FileHash -LiteralPath $p -Algorithm SHA256).Hash } else { 'MISSING' }
  Record ('file ' + $f) $exists $h | Out-Null
}
$cache = Join-Path $bin 'mod_meta_cache.dat'
$cacheDir = Join-Path $art 'cache_backup'
function Archive-Cache($tag) {
  if (Test-Path -LiteralPath $cache) {
    New-Item -ItemType Directory -Force -Path $cacheDir | Out-Null
    $dst = Join-Path $cacheDir ('mod_meta_cache_' + $tag + '_' + (Get-Date -Format 'HHmmss') + '.dat')
    Move-Item -LiteralPath $cache -Destination $dst
    $script:logLines.Add('[CLEANUP] archived ' + $tag + ' cache -> ' + $dst)
    Write-Host ('[CLEANUP] archived ' + $tag + ' cache -> ' + $dst)
  }
}
Archive-Cache 'pre-existing'
$cacheClean = -not (Test-Path -LiteralPath $cache)
Record 'no mod_meta_cache.dat in bin' $cacheClean $(if ($cacheClean) { 'clean' } else { 'MOVE TO ARCHIVE BEFORE PACKAGING' }) | Out-Null

$allOk = $hygieneOk -and $cacheClean

Write-Output '=== GATE 2: cargo test --release ==='
if ($SkipCargoTest) {
  Record 'cargo test' $true 'skipped by -SkipCargoTest' | Out-Null
} else {
  $cargoOut = & cargo test --release --manifest-path (Join-Path $repo 'rust\mo2core\Cargo.toml') 2>&1 | Out-String
  $cargoOk = ($LASTEXITCODE -eq 0)
  $summary = ($cargoOut -split "`n" | Where-Object { $_ -match 'test result:' }) -join ' | '
  Record 'cargo test --release' $cargoOk $summary | Out-Null
  if (-not $cargoOk) { $allOk = $false; $logLines.Add($cargoOut) }
}

Write-Output '=== GATE 3: G1 differential baseline ==='
$diffOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_diff.ps1') 2>&1 | Out-String
$diffOk = ($LASTEXITCODE -eq 0) -and ($diffOut -match 'DIFF_PASS')
Record 'run_diff.ps1 (mo2core text+binary)' $diffOk $(if ($diffOk) { 'DIFF_PASS' } else { 'DIFF_FAIL' }) | Out-Null
if (-not $diffOk) { $allOk = $false; $logLines.Add($diffOut) }

$metaOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_meta_diff.ps1') 2>&1 | Out-String
$metaOk = ($LASTEXITCODE -eq 0) -and ($metaOut -match 'META_DIFF_PASS')
Record 'run_meta_diff.ps1 (meta.ini C++/Rust)' $metaOk $(if ($metaOk) { 'compare mismatches=0' } else { 'META_DIFF_FAIL' }) | Out-Null
if (-not $metaOk) { $allOk = $false; $logLines.Add($metaOut) }

$envOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_env_diff.ps1') 2>&1 | Out-String
$envOk = ($LASTEXITCODE -eq 0) -and ($envOut -match 'ENV_DIFF_PASS')
Record 'run_env_diff.ps1 (cmdline C++/Rust)' $envOk $(if ($envOk) { 'compare mismatches=0' } else { 'ENV_DIFF_FAIL' }) | Out-Null
if (-not $envOk) { $allOk = $false; $logLines.Add($envOut) }

Write-Output '=== GATE 4: GUI startup probes (Rust + C++) ==='
if ($SkipGuiProbe) {
  Record 'GUI probes' $true 'skipped by -SkipGuiProbe' | Out-Null
} else {
  foreach ($probe in @('probe_startup.ps1','probe_startup_cpp.ps1')) {
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot $probe) 2>&1 | Out-String
    $bad = ($out -match 'bad binary|truncated|empty tree') -or ($out -match '[1-9][0-9]*\s+bad lines')
    # Require completed directory refresh evidence, not just 'starting Mod Organizer':
    # previously a run that crashed before refresh would still report PASS.
    if ($probe -eq 'probe_startup.ps1') {
      $summary = ($out -split [char]10 | Where-Object { $_ -match 'rust refresher:.*files' } | Select-Object -Last 1)
      $ok = ($LASTEXITCODE -eq 0) -and (-not $bad) -and ($out -match 'starting Mod Organizer') -and ($out -match 'rust refresher:.*0 bad lines')
    } else {
      $summary = ($out -split [char]10 | Where-Object { $_ -match 'DirectoryRefresher::refresh' } | Select-Object -Last 1)
      $ok = ($LASTEXITCODE -eq 0) -and (-not $bad) -and ($out -match 'starting Mod Organizer') -and ($out -match 'DirectoryRefresher::refresh')
    }
    $detail = if ($ok -and $summary) { $summary.Trim() } else { 'check log (missing refresh completion or bad lines)' }
    Record $probe $ok $detail | Out-Null
    if (-not $ok) { $allOk = $false; $logLines.Add($out) }
  }
}

Write-Output '=== GATE 5: G2 CLI VFS + cross-process dirprobe ==='
if ($SkipVfsProbe) {
  Record 'VFS probes' $true 'skipped by -SkipVfsProbe' | Out-Null
} else {
  $vfsOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_vfstest.ps1') 2>&1 | Out-String
  $vfsOk = ($LASTEXITCODE -eq 0) -and ($vfsOut -match 'MO2_EXIT=0') -and ($vfsOut -match 'OPEN_OK')
  Record 'run_vfstest.ps1' $vfsOk $(if ($vfsOk) { 'OPEN_OK, MO2_EXIT=0' } else { 'check log' }) | Out-Null
  if (-not $vfsOk) { $allOk = $false; $logLines.Add($vfsOut) }

  $dirOut = & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'run_dirprobe.ps1') 2>&1 | Out-String
  $dirOk = ($LASTEXITCODE -eq 0) -and ($dirOut -match 'DIRPROBE_PASS')
  Record 'run_dirprobe.ps1' $dirOk $(if ($dirOk) { 'DIRPROBE_PASS' } else { 'DIRPROBE_FAIL' }) | Out-Null
  if (-not $dirOk) { $allOk = $false; $logLines.Add($dirOut) }
}

$manual = @(
  'MANUAL 1: fresh unzip to a clean folder, two startup rounds, alive=True / bad_lines=0',
  'MANUAL 2: N real SKSE launches to main menu (user-operated; V3 instance read-only)',
  'MANUAL 3: verify README recommended version + GitHub Release body + zip SHA256'
)
foreach ($m in $manual) { $logLines.Add($m); Write-Output $m }

Archive-Cache 'probe-generated'
Record 'bin clean after probes' (-not (Test-Path -LiteralPath $cache)) 'ready for packaging' | Out-Null

$verdict = if ($allOk) { 'GATE_AUTO_PASS (manual items still required)' } else { 'GATE_AUTO_FAIL' }
$logLines.Add($verdict)
Write-Output $verdict
[IO.File]::WriteAllText($report, ($logLines -join "`r`n") + "`r`n", (New-Object Text.UTF8Encoding($false)))
Write-Output ('REPORT=' + $report)
if (-not $allOk) { exit 1 }
