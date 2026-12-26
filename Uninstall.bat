@echo off
setlocal EnableExtensions
title HKStrokeIME Uninstaller

net session >nul 2>&1
if %errorlevel% equ 0 goto :run_uninstall

echo [INFO] Requesting administrator privileges...
set "HKSTROKE_SELF=%~f0"
powershell.exe -NoProfile -ExecutionPolicy Bypass -Command "Start-Process -FilePath $env:HKSTROKE_SELF -Verb RunAs"
set "ELEV_RC=%errorlevel%"
if %ELEV_RC% neq 0 (
    echo [ERROR] Elevation was cancelled or failed ^(exit code %ELEV_RC%^).
    pause
    exit /b 1
)
exit /b 0

:run_uninstall
cd /d "%~dp0"
if not exist "%~dp0scripts\uninstall.ps1" (
    echo [ERROR] Missing scripts\uninstall.ps1 in "%~dp0".
    pause
    exit /b 1
)

echo [INFO] Running HKStrokeIME uninstaller...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\uninstall.ps1" -SkipPause
set "RC=%errorlevel%"
if %RC% neq 0 (
    echo.
    echo [ERROR] HKStrokeIME uninstallation failed ^(exit code %RC%^).
    pause
    exit /b %RC%
)

echo.
echo [OK] HKStrokeIME uninstalled successfully ^(exit code 0^).
pause
exit /b 0
