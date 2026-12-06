param(
    [string]$PackageRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..\..')).Path
)
$ErrorActionPreference = 'Stop'
$sourceRoot = Join-Path $PackageRoot 'source'
$adapterRoot = Join-Path $PackageRoot 'dependencies\AsyncHttpsJsonAdapter-v0.1.0'
$jsonRoot = Join-Path $PackageRoot 'dependencies\ArduinoJson-7.4.3'
$jsonSource = Join-Path $jsonRoot 'src'
$coreSource = Join-Path $sourceRoot 'src'
$testRoot = Join-Path $adapterRoot 'tests'
$adapterSource = Join-Path $adapterRoot 'src'
$stubSource = Join-Path $PSScriptRoot 'socket_address_stubs.cpp'
$checkVersion = Join-Path $testRoot 'check_dependency_version.py'
$python = if ($env:PYTHON) { $env:PYTHON } else { 'python' }
$compilerName = if ($env:CXX) { $env:CXX } else { 'g++' }
$compiler = Get-Command $compilerName -ErrorAction SilentlyContinue
if (-not $compiler) { throw "Host compiler '$compilerName' is not on PATH." }
if (-not (Test-Path -LiteralPath (Join-Path $jsonRoot 'library.properties'))) {
    throw "Missing pinned ArduinoJson 7.4.3 source: $jsonRoot"
}
& $python $checkVersion $jsonSource
if ($LASTEXITCODE -ne 0) { throw 'ArduinoJson dependency version check failed.' }
$buildRoot = Join-Path $env:TEMP 'asynchttps-adapter-closeout-tests'
New-Item -ItemType Directory -Force -Path $buildRoot | Out-Null
$flags = @('-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread', '-DASYNC_HTTPS_TEST_HOOKS')
$includePaths = @(
    '-I', (Join-Path $testRoot 'host_stubs'),
    '-I', (Join-Path $sourceRoot 'tests\host_stubs'),
    '-I', $coreSource,
    '-I', $adapterSource,
    '-I', $jsonSource
)
$exe = Join-Path $buildRoot 'test_json_adapter.exe'
& $compiler.Source @flags @includePaths `
    (Join-Path $testRoot 'test_json_adapter.cpp') `
    (Join-Path $testRoot 'host_stubs\stub_runtime.cpp') `
    $stubSource `
    (Join-Path $coreSource 'ResponseWriter.cpp') `
    (Join-Path $coreSource 'RequestView.cpp') `
    '-o' $exe
if ($LASTEXITCODE -ne 0) { throw "Adapter host compile failed ($LASTEXITCODE)." }
& $exe
if ($LASTEXITCODE -ne 0) { throw "Adapter host regression failed ($LASTEXITCODE)." }
$profiles = @(
    (Join-Path $adapterRoot 'extras/tests/profiles/JsonCoreFirst.cpp'),
    (Join-Path $adapterRoot 'extras/tests/profiles/JsonCoreLast.cpp'),
    (Join-Path $adapterRoot 'extras/tests/profiles/JsonAdapterSurface.cpp'),
    (Join-Path $adapterRoot 'extras/tests/profiles/ArduinoJsonCustomCompatibility/JsonCustomCoreFirst.cpp'),
    (Join-Path $adapterRoot 'extras/tests/profiles/ArduinoJsonCustomCompatibility/JsonCustomCoreLast.cpp'),
    (Join-Path $adapterRoot 'extras/tests/profiles/ArduinoJsonCustomCompatibility/JsonAdapterSurface.cpp')
)
foreach ($profile in $profiles) {
    $object = Join-Path $buildRoot (([IO.Path]::GetFileNameWithoutExtension($profile)) + '.o')
    $profileIncludes = $includePaths + @('-I', (Split-Path -Parent $profile))
    & $compiler.Source @flags @profileIncludes -c $profile -o $object
    if ($LASTEXITCODE -ne 0) { throw "Adapter profile compile failed: $profile" }
}
Write-Output 'ArduinoJson Core-first/Core-last and Adapter surface profiles: PASS (6/6)'
