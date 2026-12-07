@echo off
title MiniEmbedBuddy LOCAL - keep this window open
cd /d "%~dp0"
set MINIBUDDY_ONLINE=

taskkill /IM minibuddy.exe /F >nul 2>&1
start "" /b minibuddy.exe
timeout /t 3 /nobreak >nul

echo.
echo ============================================================
echo   Local address:   http://localhost:8080
echo   Keep this window open. Closing it stops the server.
echo ============================================================
echo.

if exist "C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe" (
  start "" "C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe" http://localhost:8080
  echo Opened in Microsoft Edge.
) else (
  echo Edge not found - please open http://localhost:8080 manually.
)

echo.
echo Press any key to STOP the server and close this window.
pause >nul
taskkill /IM minibuddy.exe /F >nul 2>&1