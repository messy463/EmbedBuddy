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
  start "" "http://127.0.0.1:%PORT%"
  exit /b 0
)

if not exist "minibuddy.exe" (
  echo [ERROR] minibuddy.exe not found in:
  echo %CD%
  echo Run: bash build.sh
  pause
  exit /b 1
)

if not exist "frontend\index.html" (
  echo [ERROR] frontend\index.html not found.
  echo Please run start.bat from the complete project directory (frontend, config.example.json, src...).
  pause
  exit /b 1
)

echo Starting 嵌入式单片机工程辅助Agent from %CD% on port %PORT% ...
echo Keep the 嵌入式单片机工程辅助Agent server window open while using the web interface.
start "嵌入式单片机工程辅助Agent" /D "%~dp0" cmd /k minibuddy.exe
timeout /t 2 /nobreak >nul
start "" "http://127.0.0.1:%PORT%"
echo Browser opened at http://127.0.0.1:%PORT%
echo Close the 嵌入式单片机工程辅助Agent server window to stop the service.
