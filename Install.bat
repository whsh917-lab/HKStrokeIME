@echo off
setlocal EnableExtensions
title HKStrokeIME Installer

net session >nul 2>&1
if %errorlevel% equ 0 goto :run_install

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

:run_install
cd /d "%~dp0"
if not exist "%~dp0scripts\install.ps1" (
    echo [ERROR] Missing scripts\install.ps1 in "%~dp0".
    pause
    exit /b 1
)

echo [INFO] Running HKStrokeIME installer...
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\install.ps1" -SkipPause
set "RC=%errorlevel%"
if %RC% neq 0 (
    echo.
    echo [ERROR] HKStrokeIME installation failed ^(exit code %RC%^).
    pause
    exit /b %RC%
)

echo.
echo [OK] HKStrokeIME installed successfully ^(exit code 0^).
pause
exit /b 0
