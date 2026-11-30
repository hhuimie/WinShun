param(
    [Parameter(Mandatory = $true)][string]$QtDir,
    [string]$BuildDir = 'build/ime-field-probe',
    [string]$OutputDir = 'dist/ime-field-probe'
)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
. (Join-Path $repo 'scripts/devshell.ps1')
$qt = (Resolve-Path -LiteralPath $QtDir).Path
$build = [IO.Path]::GetFullPath($BuildDir, $repo)
$out = [IO.Path]::GetFullPath($OutputDir, $repo)
if (Test-Path -LiteralPath $out) { throw 'Use a fresh OutputDir; existing deliveries are not overwritten.' }
if (Test-Path -LiteralPath (Join-Path $build 'evidence')) { throw 'Use a fresh BuildDir; existing test evidence is not overwritten.' }
& cmake -S $PSScriptRoot -B $build -G Ninja '-DCMAKE_BUILD_TYPE=Release' "-DCMAKE_PREFIX_PATH=$qt"
if ($LASTEXITCODE) { throw 'Probe configuration failed.' }
& cmake --build $build --target WinShunImeProbe --parallel 2
if ($LASTEXITCODE) { throw 'Probe compilation failed.' }
$buildPath = $env:PATH
try {
    $env:PATH = "$(Join-Path $qt 'bin');$buildPath"
    & ctest --test-dir $build --output-on-failure -R '^ime_probe_(default|tsf_prewarm)$'
    if ($LASTEXITCODE) { throw 'Probe self-tests failed.' }
} finally { $env:PATH = $buildPath }
$package = Join-Path $out 'WinShunImeProbe'
New-Item -ItemType Directory -Path $package | Out-Null
$exe = Join-Path $package 'WinShunImeProbe.exe'
Copy-Item -LiteralPath (Join-Path $build 'WinShunImeProbe.exe') -Destination $exe
& (Join-Path $qt 'bin/windeployqt.exe') --release --qmldir $PSScriptRoot $exe
if ($LASTEXITCODE) { throw 'Qt deployment failed.' }
"[Paths]`nPrefix=.`nPlugins=.`nQmlImports=qml`n" | Set-Content -LiteralPath (Join-Path $package 'qt.conf') -Encoding ascii
foreach ($name in @('README.md','Start-Default.cmd','Start-TsfPrewarm.cmd')) {
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot $name) -Destination $package
}
if (Test-Path -LiteralPath (Join-Path $repo 'LICENSE')) {
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination (Join-Path $package 'LICENSE.txt')
}
$commit = (& git -C $repo rev-parse HEAD).Trim()
if ($LASTEXITCODE -or $commit -notmatch '^[0-9a-f]{40}$') { throw 'Source identity could not be established.' }
$commit | Set-Content -LiteralPath (Join-Path $package 'SOURCE_COMMIT.txt') -Encoding ascii
function Invoke-Probe([string]$argumentLine) {
    $process = Start-Process -FilePath $exe -ArgumentList $argumentLine -NoNewWindow -PassThru
    try {
        if (-not $process.WaitForExit(30000)) {
            $process.Kill()
            $process.WaitForExit()
            throw 'Deployed self-test timed out; evidence is preserved.'
        }
        return $process.ExitCode
    } finally { $process.Dispose() }
}
$runtimeVars = @('PATH','QT_PLUGIN_PATH','QT_QPA_PLATFORM_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_IM_MODULE','QT_IM_MODULES','QT_QPA_PLATFORM','QT_QUICK_BACKEND')
$saved = @{}
foreach ($name in $runtimeVars) { $saved[$name] = [Environment]::GetEnvironmentVariable($name, 'Process') }
try {
    $env:PATH = "$env:SystemRoot/System32;$env:SystemRoot"
    foreach ($name in @('QT_PLUGIN_PATH','QT_QPA_PLATFORM_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_IM_MODULE','QT_IM_MODULES')) {
        [Environment]::SetEnvironmentVariable($name, $null, 'Process')
    }
    $env:QT_QPA_PLATFORM = 'windows'
    $env:QT_QUICK_BACKEND = 'software'
    foreach ($mode in @('default','tsf-prewarm')) {
        $testOut = Join-Path $build "package-evidence/$mode"
        $arguments = '--self-test --verify-deployed --output "{0}"' -f $testOut
        if ($mode -eq 'tsf-prewarm') { $arguments += ' --tsf-prewarm' }
        $probeExit = Invoke-Probe $arguments
        if ($probeExit -ne 0) { throw "Deployed probe failed in mode $mode (exit $probeExit)." }
        $result = Get-Content -Raw -LiteralPath (Join-Path $testOut 'self-test.json') | ConvertFrom-Json
        if ($result.passed -ne $true -or $result.realImeTested -ne $false) { throw "Invalid self-test report for $mode." }
        $origin = @($result.checks | Where-Object { $_.name -eq 'deployed_qt_libraries_and_plugins_are_local' })
        if ($origin.Count -ne 1 -or $origin[0].passed -ne $true) { throw "Missing passing runtime-origin check for $mode." }
        $reportFile = Join-Path $testOut 'self-test.json'
        $eventFile = Join-Path $testOut 'events.jsonl'
        $before = @((Get-FileHash -LiteralPath $reportFile).Hash, (Get-FileHash -LiteralPath $eventFile).Hash)
        $probeExit = Invoke-Probe $arguments
        if ($probeExit -ne 2) { throw "Existing output was not rejected for $mode (exit $probeExit)." }
        $after = @((Get-FileHash -LiteralPath $reportFile).Hash, (Get-FileHash -LiteralPath $eventFile).Hash)
        if (Compare-Object $before $after) { throw "Existing evidence changed for $mode." }
    }
} finally {
    foreach ($name in $runtimeVars) { [Environment]::SetEnvironmentVariable($name, $saved[$name], 'Process') }
}
$files = Get-ChildItem -LiteralPath $package -File -Recurse | Sort-Object FullName
$hashes = foreach ($file in $files) {
    $relative = [IO.Path]::GetRelativePath($package, $file.FullName).Replace([char]92, [char]47)
    '{0}  {1}' -f (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant(), $relative
}
$hashes | Set-Content -LiteralPath (Join-Path $package 'SHA256SUMS.txt') -Encoding ascii
$zip = Join-Path $out ("WinShun-ime-field-probe-{0}.zip" -f $commit.Substring(0,8))
Compress-Archive -Path $package -DestinationPath $zip -CompressionLevel Optimal
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $([IO.Path]::GetFileName($zip))" | Set-Content -LiteralPath (Join-Path $out 'SHA256SUMS.txt') -Encoding ascii
$commit | Set-Content -LiteralPath (Join-Path $out 'SOURCE_COMMIT.txt') -Encoding ascii
Write-Output "Portable probe verified: $zip"
Write-Output "SHA256: $hash"
