# SPDX-License-Identifier: Apache-2.0
# Build only. Both profiles share open_logger/.local/lr24.key (gitignored).
# Supply -UseCurrentEnvironment if west and the Zephyr environment are already configured.
[CmdletBinding()]
param(
    [ValidateSet('standard', 'vision', 'both')]
    [string]$Profile = 'standard',
    [switch]$UseCurrentEnvironment
)

$ErrorActionPreference = 'Stop'
$SourceRoot = (Get-Item -LiteralPath (Join-Path $PSScriptRoot '..')).FullName
if ($SourceRoot -match '\s') {
    throw 'Place this repository in a path without spaces before running west build.'
}

if (-not $UseCurrentEnvironment) {
    . (Join-Path $PSScriptRoot 'zephyr-env.ps1')
}

if (-not (Get-Command west -ErrorAction SilentlyContinue)) {
    throw 'Activate a Zephyr environment with west first, or configure zephyr-env.ps1 environment variables.'
}

if (-not $UseCurrentEnvironment -and $env:WEST_PYTHON -and -not (Test-Path -LiteralPath $env:WEST_PYTHON)) {
    throw 'Check WEST_PYTHON / ZEPHYR_WORKSPACE in tools/zephyr-env.ps1 or pass -UseCurrentEnvironment.'
}

$AppDir = Join-Path $SourceRoot 'open_logger'
$Board = 'xiao_nrf54lm20a/nrf54lm20a/cpuapp'
$Variants = if ($Profile -eq 'both') { @('standard', 'vision') } else { @($Profile) }

if (-not $env:OPEN_LOGGER_LR24_KEY -and -not (Test-Path -LiteralPath (Join-Path $AppDir '.local\lr24.key'))) {
    Write-Warning 'No lr24.key found. This build will generate a new local radio group key in open_logger/.local/lr24.key.'
}

foreach ($Variant in $Variants) {
    $BuildDir = Join-Path $AppDir "build-$Variant"
    $BuildOptions = @('build', '-p', 'auto', '-b', $Board, $AppDir, '-d', $BuildDir)
    if ($Variant -eq 'vision') {
        $BuildOptions += @('--', "-DEXTRA_CONF_FILE=$AppDir\vision.conf")
    }
    west @BuildOptions
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to build $Variant (west exit $LASTEXITCODE)."
    }
    $Image = Join-Path $BuildDir 'zephyr\zephyr.hex'
    if (-not (Test-Path -LiteralPath $Image -PathType Leaf)) {
        throw "Missing image $Image"
    }
    Write-Host "Built $Variant -> $Image"
}

Write-Host 'Build only. No device was flashed. Keep compiled firmware binaries and lr24.key private.'
