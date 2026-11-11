@echo off
setlocal
cd /d "%~dp0"
title MiniEmbedBuddy
set "PORT=8080"

if not exist "minibuddy.exe" (
  echo [ERROR] minibuddy.exe not found in:
  echo %CD%
  pause
  exit /b 1
)

echo Starting MiniEmbedBuddy from %CD% ...
echo Keep the MiniEmbedBuddy server window open while using the web interface.
start "MiniEmbedBuddy Server" /D "%~dp0" cmd /k minibuddy.exe
timeout /t 2 /nobreak >nul
start "" "http://127.0.0.1:%PORT%"
echo Browser opened at http://127.0.0.1:%PORT%
echo Close the MiniEmbedBuddy server window to stop the service.
