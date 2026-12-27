param(
  [Parameter(Mandatory=$true)][string]$Dep,
  [string]$BuildRoot = $env:MO2_BUILD_ROOT,
  [string]$QtRoot = $env:MO2_QT_ROOT,
  [string]$Generator = $env:MO2_CMAKE_GENERATOR,
  [int]$Jobs = 8
)
$ErrorActionPreference = 'Continue'
if (-not $BuildRoot) { Write-Output 'ERROR: MO2_BUILD_ROOT is not set (pass -BuildRoot or set the env var; see scripts/README.md).'; exit 2 }
if (-not $Generator) { $Generator = 'Visual Studio 18 2026' }
if (-not $QtRoot) { Write-Output 'ERROR: MO2_QT_ROOT is not set (pass -QtRoot or set the env var; see scripts/README.md).'; exit 2 }
$proj = $BuildRoot
$build = Join-Path $proj 'mo2\build'
$install = Join-Path $proj 'mo2\install'
$sup = Join-Path $build 'modorganizer_super'
$src = Join-Path $sup $Dep
if (-not (Test-Path (Join-Path $src 'CMakeLists.txt'))) { Write-Output ('NO SOURCE ' + $src); exit 1 }
$boostRoot = Join-Path $build 'boost_1_85_0'
$boostLibDir = ''
if (Test-Path $boostRoot) {
  $hit = Get-ChildItem $boostRoot -Recurse -Depth 3 -Filter 'libboost_thread*.lib' -ErrorAction SilentlyContinue | Where-Object { $_.DirectoryName -like '*lib64*' } | Select-Object -First 1
  if ($hit) { $boostLibDir = $hit.DirectoryName }
}
$defs = @(
  '-G', $Generator, '-A', 'x64',
  '-DCMAKE_BUILD_TYPE=Release',
  '-DCMAKE_INSTALL_MESSAGE=never',
  '--no-warn-unused-cli',
  ('-DCMAKE_INSTALL_PREFIX=' + $install),
  ('-DDEPENDENCIES_DIR=' + $build),
  ('-DBOOST_ROOT=' + $boostRoot),
  ('-DBOOST_LIBRARYDIR=' + $boostLibDir),
  '-DBoost_COMPILER=-vc143',
  '-DBoost_USE_STATIC_LIBS=ON',
  '-DBoost_USE_STATIC_RUNTIME=OFF',
  ('-DSPDLOG_ROOT=' + (Join-Path $build 'spdlog-v1.14.1')),
  ('-DLOOT_PATH=' + (Join-Path $build 'libloot-0.23.0-win64')),
  ('-DLZ4_ROOT=' + (Join-Path $build 'lz4-v1.9.4')),
  ('-DQT_ROOT=' + $QtRoot),
  ('-DZLIB_ROOT=' + (Join-Path $build 'zlib-v1.3.1')),
  ('-DPYTHON_ROOT=' + (Join-Path $build 'python-3.12.3')),
  ('-DSEVENZ_ROOT=' + (Join-Path $build '7zip-24.05')),
  ('-DLIBBSARCH_ROOT=' + (Join-Path $build 'libbsarch-0.0.12-release-x64')),
  ('-DBOOST_DI_ROOT=' + (Join-Path $build 'di')),
  ('-DGTEST_ROOT=' + (Join-Path $build 'googletest\build\x64\Release')),
  ('-DOPENSSL_ROOT_DIR=' + (Join-Path $build 'openssl-3.3.0')),
  ('-DDIRECTXTEX_ROOT=' + (Join-Path $build 'DirectXTex'))
)
if (Test-Path (Join-Path $proj 'deps\tomlplusplus')) {
  $defs += ('-DFETCHCONTENT_SOURCE_DIR_TOMLPLUSPLUS=' + (Join-Path $proj 'deps\tomlplusplus'))
}
$vbuild = Join-Path $src 'vsbuild'
Write-Output ('=== configure ' + $Dep + ' boostLibDir=' + $boostLibDir)
& cmake -S $src -B $vbuild @defs 2>&1 | Select-Object -Last 6 | Out-String
if ($LASTEXITCODE -ne 0) { Write-Output ('CONFIGURE_FAILED ' + $Dep); exit 1 }
Write-Output ('=== build ' + $Dep)
& cmake --build $vbuild --config RelWithDebInfo --target INSTALL -j $Jobs 2>&1 | Select-Object -Last 12 | Out-String
if ($LASTEXITCODE -ne 0) { Write-Output ('BUILD_FAILED ' + $Dep); exit 1 }
Write-Output ('DEP_OK ' + $Dep)
