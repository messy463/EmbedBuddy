param([Parameter(Mandatory=$true)][string]$Root)
$ErrorActionPreference='Stop'
foreach ($name in @('basic','custom')) {
    $sample=Join-Path $Root $name
    if (-not (Test-Path -LiteralPath (Join-Path $sample 'Libraries'))) {
        & (Join-Path $sample 'setup_keil.ps1') -SplRoot 'D:\Keil5s\pack\Keil\STM32F1xx_DFP\2.4.0' -CmsisRoot 'D:\Keil5s\pack\ARM\CMSIS\5.9.0\CMSIS\Core\Include'
    }
    $project=Join-Path $sample 'Keil\MiniEmbedBuddy.uvprojx'
    $log=Join-Path $sample 'Keil\motor_build.log'
    $p=Start-Process -FilePath 'D:\Keil5s\core\UV4\UV4.exe' -ArgumentList @('-b', ('"'+$project+'"'), '-o', ('"'+$log+'"')) -WindowStyle Hidden -PassThru
    if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id; throw 'Keil build timeout' }
    Get-Content -LiteralPath $log | Select-Object -Last 5
    if ($p.ExitCode -ne 0) { throw ('Keil build failed '+$name) }
    if (-not (Test-Path -LiteralPath (Join-Path $sample 'Keil\Objects\MiniEmbedBuddy.hex'))) { throw 'HEX missing' }
}
