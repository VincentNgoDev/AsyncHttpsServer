[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$buildRoot = Join-Path $repoRoot 'build\doxygen'
$expectedBuildRoot = Join-Path $repoRoot 'build\doxygen'

function Resolve-Executable([string]$environmentName, [string]$commandName, [string[]]$fallbacks) {
    $configured = [Environment]::GetEnvironmentVariable($environmentName)
    if ($configured -and (Test-Path -LiteralPath $configured -PathType Leaf)) {
        return (Resolve-Path -LiteralPath $configured).Path
    }
    $command = Get-Command $commandName -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command -and (Test-Path -LiteralPath $command.Source -PathType Leaf)) {
        return (Resolve-Path -LiteralPath $command.Source).Path
    }
    foreach ($candidate in $fallbacks) {
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    throw "Cannot find $commandName. Add it to PATH or set $environmentName."
}

$doxygen = Resolve-Executable 'DOXYGEN_EXECUTABLE' 'doxygen.exe' @(
    (Join-Path $env:ProgramFiles 'doxygen\bin\doxygen.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'doxygen\bin\doxygen.exe')
)
$dot = Resolve-Executable 'GRAPHVIZ_DOT' 'dot.exe' @(
    (Join-Path $env:ProgramFiles 'Graphviz\bin\dot.exe'),
    (Join-Path ${env:ProgramFiles(x86)} 'Graphviz\bin\dot.exe')
)
$doxyfile = Join-Path $repoRoot 'Doxyfile'
if (!(Test-Path -LiteralPath $doxyfile -PathType Leaf)) { throw "Missing Doxyfile: $doxyfile" }

$resolvedRoot = [IO.Path]::GetFullPath($repoRoot).TrimEnd('\') + '\'
$resolvedBuildRoot = [IO.Path]::GetFullPath($expectedBuildRoot)
if (!$resolvedBuildRoot.StartsWith($resolvedRoot, [StringComparison]::OrdinalIgnoreCase)) {
    throw "Refusing to clean a Doxygen output path outside the repository: $resolvedBuildRoot"
}
if (Test-Path -LiteralPath $buildRoot) { Remove-Item -LiteralPath $buildRoot -Recurse -Force }
New-Item -ItemType Directory -Path $buildRoot -Force | Out-Null

$dotDirectory = Split-Path -Parent $dot
$env:PATH = $dotDirectory + ';' + $env:PATH
$doxygenVersion = (& $doxygen --version 2>&1 | Out-String).Trim()
$savedErrorAction = $ErrorActionPreference
try {
    $ErrorActionPreference = 'Continue'
    $dotVersion = (& $dot -V 2>&1 | ForEach-Object { "$_" } | Out-String).Trim()
} finally {
    $ErrorActionPreference = $savedErrorAction
}
if ($LASTEXITCODE -ne 0) { throw "Graphviz dot is not executable: $dotVersion" }
@("Doxygen: $doxygenVersion ($doxygen)", "Graphviz: $dotVersion ($dot)") |
    Set-Content -LiteralPath (Join-Path $buildRoot 'tool-versions.txt') -Encoding utf8

Push-Location $repoRoot
try {
    & $doxygen $doxyfile
    $doxygenExit = $LASTEXITCODE
} finally {
    Pop-Location
}

$warningLog = Join-Path $buildRoot 'warnings.log'
$warningLines = if (Test-Path -LiteralPath $warningLog) {
    @(Get-Content -LiteralPath $warningLog | Where-Object { $_ -match 'warning:' })
} else { @() }
Write-Host "Doxygen $doxygenVersion; Graphviz $dotVersion"
Write-Host "Doxygen exit code: $doxygenExit; warnings: $($warningLines.Count)"
if ($warningLines.Count -gt 0) { $warningLines | ForEach-Object { Write-Host $_ } }
if ($doxygenExit -ne 0) { exit $doxygenExit }
if ($warningLines.Count -gt 0) { exit 2 }

$htmlRoot = Join-Path $buildRoot 'html'
$diagramRoot = Join-Path $repoRoot 'docs\diagrams'
New-Item -ItemType Directory -Path $diagramRoot -Force | Out-Null
function Copy-DoxygenGraph([string]$sourceName, [string]$targetName) {
    $source = Join-Path $htmlRoot $sourceName
    if (!(Test-Path -LiteralPath $source -PathType Leaf)) {
        throw "Expected source-generated graph not found: $sourceName"
    }
    Copy-Item -LiteralPath $source -Destination (Join-Path $diagramRoot $targetName) -Force
}
function Copy-FunctionGraph([string]$pageName, [string]$memberName, [string]$kind, [string]$targetName) {
    $page = Join-Path $htmlRoot $pageName
    $html = Get-Content -LiteralPath $page -Raw
    $escapedName = [Regex]::Escape($memberName)
    $match = [Regex]::Match($html, "href=`"#(?<anchor>a[0-9a-f]+)`">$escapedName</a>")
    if (!$match.Success) { throw "Could not resolve documented member '$memberName' in $pageName" }
    Copy-DoxygenGraph (([IO.Path]::GetFileNameWithoutExtension($pageName)) + '_' + $match.Groups['anchor'].Value + "_$kind.svg") $targetName
}

Copy-DoxygenGraph 'classasync__https_1_1_async_https_server__coll__graph.svg' 'core-api-relationships.svg'
Copy-DoxygenGraph '_async_https_sse_8h__incl.svg' 'core-header-dependencies.svg'
Copy-FunctionGraph 'classasync__https_1_1_async_https_sse.html' 'openStream' 'cgraph' 'core-request-call-graph.svg'
Copy-FunctionGraph 'classasync__https_1_1_async_https_sse.html' 'closeClient' 'icgraph' 'core-sse-close-client-callers.svg'
$python = Get-Command python -ErrorAction SilentlyContinue
if (!$python) { throw "Python is required to validate generated Doxygen links." }
& $python.Source (Join-Path $repoRoot 'tools\normalize_diagram_line_endings.py')
if ($LASTEXITCODE -ne 0) { throw "Doxygen SVG line-ending normalization failed ($LASTEXITCODE)." }
& $python.Source (Join-Path $repoRoot 'tools\fix_doxygen_index_anchors.py') $htmlRoot
if ($LASTEXITCODE -ne 0) { throw "Doxygen index-anchor normalization failed ($LASTEXITCODE)." }
& $python.Source (Join-Path $repoRoot 'tools\validate_docs.py') $htmlRoot
if ($LASTEXITCODE -ne 0) { throw "Doxygen link validation failed ($LASTEXITCODE)." }
Write-Host "Generated HTML under $buildRoot (ignored build output)."
