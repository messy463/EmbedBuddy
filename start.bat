@echo off
setlocal
cd /d "%~dp0"
title MiniEmbedBuddy

set "PORT=8080"
if exist "config.json" (
  for /f "usebackq delims=" %%p in (`powershell -NoProfile -Command "try { (Get-Content config.json -Raw ^| ConvertFrom-Json).port } catch { }"`) do set "PORT=%%p"
) else (
  echo [INFO] config.json not found. Generation works with the rule engine.
  echo [INFO] For project modification / AI repair, copy config.example.json to config.json and fill llm.api_key.
)

if not exist "minibuddy.exe" (
  echo [ERROR] minibuddy.exe not found in:
  echo %CD%
  echo Run: bash build.sh
  pause
  exit /b 1
)

echo Starting MiniEmbedBuddy from %CD% on port %PORT% ...
echo Keep the MiniEmbedBuddy server window open while using the web interface.
start "MiniEmbedBuddy Server" /D "%~dp0" cmd /k minibuddy.exe
timeout /t 2 /nobreak >nul
start "" "http://127.0.0.1:%PORT%"
echo Browser opened at http://127.0.0.1:%PORT%
echo Close the MiniEmbedBuddy server window to stop the service.
