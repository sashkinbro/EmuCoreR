param(
    [Parameter(Mandatory = $true)][string]$Serial,
    [string]$CoreLibrary,
    [string]$DeviceBiosPath = '',
    [string]$DeviceGamePath = '',
    [int]$Cases = 400,
    [int]$Seed = 1,
    [string]$Sdk = "$env:LOCALAPPDATA/Android/Sdk"
)
$ErrorActionPreference = 'Stop'
$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '../../..'))
$adb = Join-Path $Sdk 'platform-tools/adb.exe'
$toolchain = Join-Path $Sdk 'ndk/29.0.14206865/toolchains/llvm/prebuilt/windows-x86_64'
$clang = Join-Path $toolchain 'bin/clang++.exe'
$runtime = Join-Path $toolchain 'sysroot/usr/lib/aarch64-linux-android/libc++_shared.so'
$remoteRoot = '/data/local/tmp/ecr-state-oracle-bin'

if ([string]::IsNullOrWhiteSpace($CoreLibrary)) {
    $CoreLibrary = Get-ChildItem -LiteralPath (Join-Path $repoRoot 'app/.cxx/Debug') -Recurse -Filter libecr_android.so |
        Sort-Object LastWriteTimeUtc -Descending | Select-Object -First 1 -ExpandProperty FullName
}
if (!$CoreLibrary -or !(Test-Path -LiteralPath $CoreLibrary)) {
    throw 'Build :app:assembleDebug first so libecr_android.so exists.'
}

Push-Location $repoRoot
try {
    New-Item -ItemType Directory -Force build/oracles | Out-Null
    $executable = 'build/oracles/state_oracle'
    & $clang --target=aarch64-none-linux-android26 -std=c++17 -O2 -Wall -Wextra -static-libstdc++ `
        -Icore/ecr/dep/libecr-common/include core/ecr/oracles/state_oracle.cpp -ldl -o $executable
    if ($LASTEXITCODE -ne 0) { throw 'State oracle compilation failed.' }

    & $adb -s $Serial shell mkdir -p $remoteRoot
    foreach ($upload in @(@($CoreLibrary, 'libecr_android.so'), @($runtime, 'libc++_shared.so'), @($executable, 'state_oracle'))) {
        & $adb -s $Serial push $upload[0] "$remoteRoot/$($upload[1])" | Out-Null
        if ($LASTEXITCODE -ne 0) { throw "Failed uploading $($upload[0])." }
    }
    & $adb -s $Serial shell chmod 755 "$remoteRoot/state_oracle"

    $extraArgs = "--cases $Cases --seed $Seed"
    if ($DeviceBiosPath) { $extraArgs += " --bios '$DeviceBiosPath'" }
    if ($DeviceGamePath) { $extraArgs += " --game '$DeviceGamePath'" }
    & $adb -s $Serial shell "LD_LIBRARY_PATH=$remoteRoot $remoteRoot/state_oracle $remoteRoot/libecr_android.so $extraArgs"
    if ($LASTEXITCODE -ne 0) { throw "State oracle failed (exit $LASTEXITCODE)." }
} finally {
    Pop-Location
}
