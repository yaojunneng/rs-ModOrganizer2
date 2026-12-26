$ErrorActionPreference = 'Continue'
$sup = 'E:\Modding\projects\mo2-rust-rebuild\mo2\build\modorganizer_super'
$cutoff = '2024-08-05T00:00:00'
$items = @(
  @('installer_fomod', 'modorganizer-installer_fomod'),
  @('preview_base', 'modorganizer-preview_base'),
  @('preview_bsa', 'modorganizer-preview_bsa'),
  @('bsa_packer', 'modorganizer-bsa_packer'),
  @('bsa_extractor', 'modorganizer-bsa_extractor'),
  @('installer_quick', 'modorganizer-installer_quick'),
  @('installer_manual', 'modorganizer-installer_manual')
)
foreach ($it in $items) {
  $name = $it[0]; $repo = $it[1]
  $dest = Join-Path $sup $name
  if (Test-Path (Join-Path $dest '.git')) { Write-Output ("$name exists"); continue }
  $ok = $false
  foreach ($proxy in @('https://gh-proxy.com/','https://gh-proxy.org/')) {
    if (Test-Path $dest) { Remove-Item -Recurse -Force $dest -ErrorAction SilentlyContinue }
    $env:GIT_TERMINAL_PROMPT = '0'
    git clone --quiet ($proxy + "https://github.com/ModOrganizer2/$repo.git") $dest 2>$null
    if ($LASTEXITCODE -eq 0 -and (Test-Path (Join-Path $dest '.git'))) { $ok = $true; break }
  }
  if (-not $ok) { Write-Output ("$name CLONE_FAILED"); continue }
  $sha = (git -C $dest rev-list -1 --before=$cutoff HEAD 2>$null)
  if ($sha) {
    git -C $dest checkout -q $sha 2>$null
    $short = (git -C $dest rev-parse --short HEAD)
    $dt = (git -C $dest show -s --format=%ci HEAD)
    Write-Output ("$name OK $short $dt")
  } else {
    Write-Output ("$name NO_CUTOFF_COMMIT head=" + (git -C $dest rev-parse --short HEAD))
  }
}