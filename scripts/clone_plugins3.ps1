$ErrorActionPreference = 'Continue'
$env:GIT_TERMINAL_PROMPT='0'; $env:GCM_INTERACTIVE='never'
$sup = 'E:\Modding\projects\mo2-rust-rebuild\mo2\build\modorganizer_super'
$cutoff = '2024-08-05T00:00:00'
$items = @(
  @('installer_wizard','modorganizer-installer_wizard'),
  @('check_fnis','modorganizer-check_fnis'),
  @('diagnose_basic','modorganizer-diagnose_basic'),
  @('installer_bain','modorganizer-installer_bain'),
  @('installer_bundle','modorganizer-installer_bundle'),
  @('bsa_packer','modorganizer-bsapacker'),
  @('installer_omod','modorganizer-installer_omod')
)
foreach ($it in $items) {
  $name = $it[0]; $repo = $it[1]
  $dest = Join-Path $sup $name
  if (Test-Path (Join-Path $dest '.git')) { Write-Output ("$name exists"); continue }
  $ok = $false
  foreach ($proxy in @('https://gh-proxy.com/','https://gh-proxy.org/')) {
    $env:GIT_TERMINAL_PROMPT='0'; $env:GCM_INTERACTIVE='never'
    & git -c credential.helper= -c core.askPass= -c credential.interactive=never clone --quiet ($proxy + "https://github.com/ModOrganizer2/$repo.git") $dest 2>$null
    if ($LASTEXITCODE -eq 0 -and (Test-Path (Join-Path $dest '.git'))) { $ok = $true; break }
  }
  if (-not $ok) { Write-Output ("$name CLONE_FAILED"); continue }
  $sha = (& git -C $dest rev-list -1 --before=$cutoff HEAD 2>$null)
  if ($sha) {
    & git -C $dest checkout -q $sha 2>$null
    $short = (& git -C $dest rev-parse --short HEAD)
    $dt = (& git -C $dest show -s --format=%ci HEAD)
    Write-Output ("$name OK $short $dt")
  } else {
    Write-Output ("$name NO_CUTOFF head=" + (& git -C $dest rev-parse --short HEAD))
  }
}