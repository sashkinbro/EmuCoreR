param(
    [Parameter(Mandatory = $true)][string]$Serial,
    [string]$CoreLibrary = '',
    [string]$BiosPath = '',
    [int]$Frames = 120,
    [string]$GamePath = '',
    [int]$GameFrames = 180,
    [string]$DumpDir = '',
    [switch]$SkipVulkan,
    [string]$Sdk = "$env:LOCALAPPDATA/Android/Sdk"
)
$ErrorActionPreference = 'Stop'

$cpuParams = @{ Serial = $Serial; Frames = $Frames; GameFrames = $GameFrames; Sdk = $Sdk }
if (-not [string]::IsNullOrWhiteSpace($CoreLibrary)) { $cpuParams['CoreLibrary'] = $CoreLibrary }
if (-not [string]::IsNullOrWhiteSpace($BiosPath)) { $cpuParams['BiosPath'] = $BiosPath }
if (-not [string]::IsNullOrWhiteSpace($GamePath)) { $cpuParams['GamePath'] = $GamePath }

$gpuParams = @{ Serial = $Serial; Sdk = $Sdk }
if (-not [string]::IsNullOrWhiteSpace($CoreLibrary)) { $gpuParams['CoreLibrary'] = $CoreLibrary }
if (-not [string]::IsNullOrWhiteSpace($DumpDir)) { $gpuParams['DumpDir'] = $DumpDir }
if ($SkipVulkan) { $gpuParams['SkipVulkan'] = $true }

Write-Output '=========================================='
Write-Output ' Running EmuCoreR ECR CPU Accuracy Oracle '
Write-Output '=========================================='
& (Join-Path $PSScriptRoot 'run_cpu_oracle.ps1') @cpuParams

Write-Output ''
Write-Output '=========================================='
Write-Output ' Running EmuCoreR ECR GPU Accuracy Oracle '
Write-Output '=========================================='
& (Join-Path $PSScriptRoot 'run_gpu_oracle.ps1') @gpuParams

Write-Output ''
Write-Output '=========================================='
Write-Output ' Running EmuCoreR ECR System Oracle       '
Write-Output '=========================================='
$systemParams = @{ Serial = $Serial; Sdk = $Sdk }
if (-not [string]::IsNullOrWhiteSpace($CoreLibrary)) { $systemParams['CoreLibrary'] = $CoreLibrary }
& (Join-Path $PSScriptRoot 'run_system_oracle.ps1') @systemParams

Write-Output ''
Write-Output 'ALL CPU, GPU AND SYSTEM ORACLES PASSED.'
