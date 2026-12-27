param(
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$Profile = 'V3test'
)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set.'; exit 2 }
$bin = Join-Path $BuildRoot 'mo2\install\bin'
$probe = Join-Path $BuildRoot 'dirprobe.exe'
$marker = Join-Path $BuildRoot 'dirprobe_result.txt'
if (-not (Test-Path -LiteralPath $probe)) { Write-Output ('ERROR: missing ' + $probe); exit 2 }
if (Test-Path -LiteralPath $marker) {
  Move-Item -LiteralPath $marker -Destination ($marker + '.old_' + (Get-Date -Format 'HHmmss')) -Force
}
$p = Start-Process -FilePath (Join-Path $bin 'ModOrganizer.exe') `
  -ArgumentList ('-p ' + $Profile + ' run "' + $probe + '"') `
  -WorkingDirectory $bin -PassThru
if (-not $p.WaitForExit(45000)) {
  Write-Output 'DIRPROBE_TIMEOUT'
  Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
  exit 1
}
Write-Output ('MO2_EXIT=' + $p.ExitCode)
Start-Sleep -Milliseconds 500
if (-not (Test-Path -LiteralPath $marker)) { Write-Output 'DIRPROBE_FAIL no marker'; exit 1 }
$text = Get-Content -LiteralPath $marker -Raw -Encoding UTF8
Write-Output $text
$ok = ($p.ExitCode -eq 0) -and ($text -match 'FIND_FIRST_OK') -and ($text -match 'NTQUERY_OK') -and ($text -match 'DIRPROBE_DONE')
if ($ok) { Write-Output 'DIRPROBE_PASS' } else { Write-Output 'DIRPROBE_FAIL'; exit 1 }
