@echo off
rem FightingNX: installs the build tools that are missing, then opens the installer window.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\win\bootstrap.ps1"
if errorlevel 1 (
    echo.
    echo Setup stopped. Read the message above, fix it, then run this file again.
    pause
    exit /b 1
)
