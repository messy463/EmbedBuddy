@echo off
chcp 65001 >nul
setlocal
cd /d "%~dp0"
title 嵌入式单片机工程辅助Agent

set "PORT=8080"
if exist "config.json" (
  for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "try { (Get-Content config.json -Raw ^| ConvertFrom-Json).port } catch { }"`) do set "PORT=%%p"
) else (
  echo [INFO] config.json not found. Generation works with the rule engine.
  echo [INFO] For project modification / AI repair, copy config.example.json to config.json and fill llm.api_key.
)

rem 如已在运行，只打开浏览器，避免重复启动
powershell -NoProfile -Command "try { $r = Invoke-RestMethod ('http://127.0.0.1:%PORT%/api/health') -TimeoutSec 2; if ($r.ok) { exit 0 } } catch { }; exit 1"
if not errorlevel 1 (
  echo [INFO] 嵌入式单片机工程辅助Agent is already running on port %PORT%.
  echo [INFO] Opening browser: http://127.0.0.1:%PORT%
  echo [INFO] Reusing the existing instance. This window will close in 5 seconds.
  echo [INFO] To restart, close the old minibuddy.exe window first.
  start "" "http://127.0.0.1:%PORT%"
  ping -n 6 127.0.0.1 >nul
  exit /b 0
)

if not exist "frontend\index.html" (
  echo [ERROR] frontend\index.html not found.
  echo Current directory: %CD%
  echo Please EXTRACT the whole zip to a folder first, then double-click start.bat in that folder.
  echo Do not double-click start.bat directly inside the zip preview window.
  pause
  exit /b 1
)

if not exist "minibuddy.exe" (
  echo [INFO] minibuddy.exe not found. Building from source with g++ ...
  where g++ >nul 2>nul
  if errorlevel 1 (
    echo [ERROR] MinGW-w64 g++ was not found in PATH.
    echo Install MinGW-w64, add its bin directory to PATH, then double-click start.bat again.
    echo Or run in Git Bash: bash build.sh
    pause
    exit /b 1
  )
  echo [INFO] Compiling minibuddy.exe with g++ ... this may take 1-3 minutes.
  echo [INFO] Please keep this window open. Progress is printed every 10 seconds.
  powershell -NoProfile -ExecutionPolicy Bypass -Command "$src = '-std=c++17 -O2 -static -D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -Iinclude src\main.cpp src\agent.cpp src\tools.cpp src\diagram.cpp src\llm.cpp src\library.cpp src\memory.cpp src\context_manager.cpp src\long_term_memory.cpp src\build.cpp src\periph.cpp src\project.cpp src\task_eval.cpp src\diagnostic.cpp src\fsapi.cpp -o minibuddy.exe -lws2_32 -lwinhttp'; $psi = New-Object System.Diagnostics.ProcessStartInfo; $psi.FileName = (Get-Command g++).Source; $psi.Arguments = $src; $psi.UseShellExecute = $false; $p = [System.Diagnostics.Process]::Start($psi); $sw = [Diagnostics.Stopwatch]::StartNew(); while (-not $p.HasExited) { Start-Sleep -Seconds 10; if (-not $p.HasExited) { Write-Host ('[INFO] Still compiling ... ' + [int]$sw.Elapsed.TotalSeconds + 's elapsed, please wait.') } }; $p.WaitForExit(); exit $p.ExitCode"
  if errorlevel 1 (
    echo [ERROR] Build failed. Check the compiler output above.
    pause
    exit /b 1
  )
  if not exist "minibuddy.exe" (
    echo [ERROR] minibuddy.exe was not created. Check the compiler output above.
    pause
    exit /b 1
  )
  echo [INFO] Build succeeded: minibuddy.exe
)

echo Starting 嵌入式单片机工程辅助Agent from %CD% on port %PORT% ...
echo Keep the 嵌入式单片机工程辅助Agent server window open while using the web interface.
start "嵌入式单片机工程辅助Agent" /D "%~dp0" minibuddy.exe
timeout /t 2 /nobreak >nul
start "" "http://127.0.0.1:%PORT%"
echo Browser opened at http://127.0.0.1:%PORT%
echo Close the 嵌入式单片机工程辅助Agent server window to stop the service.
