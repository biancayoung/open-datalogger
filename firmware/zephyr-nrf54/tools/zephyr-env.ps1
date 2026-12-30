# SPDX-License-Identifier: Apache-2.0
# Activate a local XIAO nRF54LM20A / Zephyr development environment in PowerShell.
# Override defaults via parameters or environment variables:
#   ZEPHYR_WORKSPACE, ZEPHYR_TOOLS_DIR, ZEPHYR_SDK_INSTALL_DIR, ZEPHYR_VENV_NAME
# Usage:
#   . .\firmware\zephyr-nrf54\tools\zephyr-env.ps1
#   . .\firmware\zephyr-nrf54\tools\zephyr-env.ps1 -Workspace C:\zephyrproject -Sdk C:\zephyr-sdk\zephyr-sdk-1.0.1

[CmdletBinding()]
param(
    [string]$Workspace = $(if ($env:ZEPHYR_WORKSPACE) { $env:ZEPHYR_WORKSPACE } else { Join-Path $HOME 'zephyrproject' }),
    [string]$ToolsDir = $(if ($env:ZEPHYR_TOOLS_DIR) { $env:ZEPHYR_TOOLS_DIR } else { Join-Path $HOME 'zephyr-tools' }),
    [string]$Sdk = $(if ($env:ZEPHYR_SDK_INSTALL_DIR) { $env:ZEPHYR_SDK_INSTALL_DIR } else { Join-Path $HOME 'zephyr-sdk' }),
    [string]$VenvName = $(if ($env:ZEPHYR_VENV_NAME) { $env:ZEPHYR_VENV_NAME } else { '.venv' })
)

$env:VIRTUAL_ENV = Join-Path $Workspace $VenvName
$env:ZEPHYR_BASE = Join-Path $Workspace 'zephyr'
$env:ZEPHYR_SDK_INSTALL_DIR = $Sdk
$env:ZEPHYR_TOOLCHAIN_VARIANT = 'zephyr'
$env:WEST_PYTHON = Join-Path $env:VIRTUAL_ENV 'Scripts\python.exe'
$env:PYTHONIOENCODING = 'utf-8'

$ExtraPaths = @(
    (Join-Path $env:VIRTUAL_ENV 'Scripts'),
    (Join-Path $Sdk 'hosttools\openocd\bin'),
    (Join-Path $Sdk 'gnu\arm-zephyr-eabi\bin'),
    (Join-Path $ToolsDir 'Ninja'),
    (Join-Path $ToolsDir 'gperf'),
    (Join-Path $ToolsDir 'dtc\usr\bin'),
    (Join-Path $ToolsDir '7-Zip')
) | Where-Object { Test-Path -LiteralPath $_ }

if ($ExtraPaths.Count -gt 0) {
    $env:PATH = (($ExtraPaths -join ';') + ';' + $env:PATH)
}

function global:west {
    & $env:WEST_PYTHON -m west @args
}

Write-Host 'XIAO nRF54LM20A / Zephyr environment configured.' -ForegroundColor Green
Write-Host "Workspace: $Workspace"
Write-Host "SDK:       $Sdk"
Write-Host 'Target:    xiao_nrf54lm20a/nrf54lm20a/cpuapp'
