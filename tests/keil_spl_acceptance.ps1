param(
    [string]$Uv4 = 'D:\Keil5s\core\UV4\UV4.exe',
    [string]$SplRoot = 'D:\Keil5s\pack\Keil\STM32F1xx_DFP\2.4.0',
    [string]$CmsisRoot = 'D:\Keil5s\pack\ARM\CMSIS\5.9.0\CMSIS\Core\Include'
)
# Build only. Never invoke -f (download), Flash or erase operations.
$ErrorActionPreference = 'Stop'
if (!(Test-Path -LiteralPath $Uv4)) { throw 'Keil UV4.exe not installed; pass -Uv4.' }
$workspace = Split-Path $PSScriptRoot -Parent
$fixtures = Join-Path $workspace 'output\spl_regression'
$count = 0
foreach ($name in @('led', 'key_uart', 'timer_pwm_uart', 'dht_buzzer')) {
    $sample = Join-Path $fixtures $name
    $project = Join-Path $sample 'Keil\MiniEmbedBuddy.uvprojx'
    if (!(Test-Path -LiteralPath $project)) {
        throw 'Generate fixtures by compiling/running tests/test_spl_export.cpp first.'
    }
    if (!(Test-Path -LiteralPath (Join-Path $sample 'Libraries'))) {
        & (Join-Path $sample 'setup_keil.ps1') -SplRoot $SplRoot -CmsisRoot $CmsisRoot
    }
    $log = Join-Path $sample 'Keil\keil_build.log'
    $process = Start-Process -FilePath $Uv4 -ArgumentList @('-b', ('"' + $project + '"'), '-o', ('"' + $log + '"')) -WindowStyle Hidden -PassThru
    if (!$process.WaitForExit(60000)) {
        Stop-Process -Id $process.Id -Force
        throw "Keil build timeout: $name"
    }
    if ($process.ExitCode -ne 0) {
        Get-Content -LiteralPath $log | Select-Object -Last 30
        throw "Keil build failed: $name (exit=$($process.ExitCode))"
    }
    $hex = Join-Path $sample 'Keil\Objects\MiniEmbedBuddy.hex'
    if (!(Test-Path -LiteralPath $hex) -or (Get-Item -LiteralPath $hex).Length -lt 1) { throw "HEX missing: $name" }
    Write-Output "PASS Keil build/link/HEX: $name"
    $count++
}
Write-Output "$count real Keil build scenarios passed. No hardware was accessed."
