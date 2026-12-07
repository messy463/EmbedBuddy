param([Parameter(Mandatory=$true)][string]$Root, [string[]]$Names=@('mpu6050','adc_uart'))
$ErrorActionPreference='Stop'
foreach ($name in $Names) {
    $record=Get-Content -LiteralPath (Join-Path $Root ($name+'_result.json')) -Raw -Encoding utf8 | ConvertFrom-Json
    $sample=Join-Path $Root ('output\'+$record.id+'\project')
    if (-not (Test-Path -LiteralPath (Join-Path $sample 'Libraries'))) {
        & (Join-Path $sample 'setup_keil.ps1') -SplRoot 'D:\Keil5s\pack\Keil\STM32F1xx_DFP\2.4.0' -CmsisRoot 'D:\Keil5s\pack\ARM\CMSIS\5.9.0\CMSIS\Core\Include'
    }
    $project=Join-Path $sample 'Keil\MiniEmbedBuddy.uvprojx'
    $log=Join-Path $sample 'Keil\live_build.log'
    $p=Start-Process -FilePath 'D:\Keil5s\core\UV4\UV4.exe' -ArgumentList @('-b', ('"'+$project+'"'), '-o', ('"'+$log+'"')) -WindowStyle Hidden -PassThru
    if (-not $p.WaitForExit(60000)) { Stop-Process -Id $p.Id; throw 'Keil build timeout' }
    Get-Content -LiteralPath $log | Select-Object -Last 8
    if ($p.ExitCode -ne 0) { throw ('Keil build failed '+$name) }
    if (-not (Test-Path -LiteralPath (Join-Path $sample 'Keil\Objects\MiniEmbedBuddy.hex'))) { throw 'HEX missing' }
}
