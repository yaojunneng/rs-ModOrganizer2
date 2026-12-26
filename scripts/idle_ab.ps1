$ErrorActionPreference = 'Continue'
$proj = 'E:\Modding\projects\mo2-rust-rebuild'
foreach ($i in 1..3) {
  foreach ($mode in '0', '1') {
    $out = Join-Path $proj ("idle_" + $mode + "_" + $i + ".log")
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $proj 'run_idle_refresh.ps1') -Mode $mode -Out $out | Out-Null
  }
}
'IDLE_RUNS_DONE'
