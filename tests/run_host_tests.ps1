param([string]$Cxx = $env:CXX)
$ErrorActionPreference = 'Stop'
$testRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = (Resolve-Path (Join-Path $testRoot '..')).Path
$sourceRoot = Join-Path $repoRoot 'src'
$buildRoot = Join-Path $env:TEMP 'asynchttps-server-host-tests'
New-Item -ItemType Directory -Force -Path $buildRoot | Out-Null
if (-not $Cxx) { $Cxx = 'g++' }
$compiler = Get-Command $Cxx -ErrorAction SilentlyContinue
if (-not $compiler) { throw "Host C++ compiler '$Cxx' is not installed or not on PATH." }
$extraFlags = @()
if ($env:CXXFLAGS) { $extraFlags = @($env:CXXFLAGS -split '\s+' | Where-Object { $_ }) }
$standard = if ($env:CXXSTD) { $env:CXXSTD } else { 'c++11' }
function Invoke-Test([string]$name, [string]$std, [string[]]$includes, [string[]]$defines, [string[]]$sources) {
    $exe = Join-Path $buildRoot ($name + '.exe')
    $args = @($extraFlags, "-std=$std", '-Wall','-Wextra','-Werror','-pthread') + $defines
    foreach ($inc in $includes) { $args += @('-I', $inc) }
    $args += $sources
    $args += @('-o', $exe)
    & $compiler.Source @args
    if ($LASTEXITCODE -ne 0) { throw "$name compilation failed ($LASTEXITCODE)." }
    & $exe
    if ($LASTEXITCODE -ne 0) { throw "$name failed ($LASTEXITCODE)." }
}
Invoke-Test 'test_request_lifecycle' $standard @($sourceRoot) @() @((Join-Path $testRoot 'test_request_lifecycle.cpp'))
Invoke-Test 'test_request_streaming' $standard @($sourceRoot) @() @((Join-Path $testRoot 'test_request_streaming.cpp'))
Invoke-Test 'test_sse_lifecycle' $standard @($sourceRoot) @() @((Join-Path $testRoot 'test_sse_lifecycle.cpp'))
$stubs = Join-Path $testRoot 'host_stubs'
Invoke-Test 'test_sse_manager_lifecycle' 'c++17' @($stubs,$sourceRoot) @('-DASYNC_HTTPS_TEST_HOOKS','-DASYNC_HTTPS_ENABLE_DIAGNOSTICS') @((Join-Path $testRoot 'test_sse_manager_lifecycle.cpp'),(Join-Path $stubs 'stub_runtime.cpp'),(Join-Path $sourceRoot 'AsyncHttpsSse.cpp'),(Join-Path $sourceRoot 'ResponseWriter.cpp'),(Join-Path $sourceRoot 'RequestView.cpp'))
Invoke-Test 'test_request_address' 'c++17' @($stubs,$sourceRoot) @() @((Join-Path $testRoot 'test_request_address.cpp'),(Join-Path $stubs 'stub_runtime.cpp'),(Join-Path $sourceRoot 'RequestView.cpp'))
Invoke-Test 'test_request_address_ipv4_only' 'c++17' @($stubs,$sourceRoot) @('-DLWIP_IPV6=0') @((Join-Path $testRoot 'test_request_address.cpp'),(Join-Path $stubs 'stub_runtime.cpp'),(Join-Path $sourceRoot 'RequestView.cpp'))
Invoke-Test 'test_static_file_errors' 'c++17' @($stubs,$sourceRoot) @() @((Join-Path $testRoot 'test_static_file_errors.cpp'),(Join-Path $stubs 'stub_runtime.cpp'),(Join-Path $sourceRoot 'AsyncHttpsStaticFile.cpp'),(Join-Path $sourceRoot 'ResponseWriter.cpp'),(Join-Path $sourceRoot 'RequestView.cpp'))
$python = if ($env:PYTHON) { $env:PYTHON } else { 'python' }
& $python (Join-Path $testRoot 'check_header_config_contract.py')
if ($LASTEXITCODE -ne 0) { throw 'Header configuration contract failed.' }
& $python (Join-Path $testRoot 'check_memory_contract.py')
if ($LASTEXITCODE -ne 0) { throw 'Memory contract failed.' }
& $python (Join-Path $testRoot 'check_diagnostics_memory_contract.py')
if ($LASTEXITCODE -ne 0) { throw 'Diagnostics memory contract failed.' }
