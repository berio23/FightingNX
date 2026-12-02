@echo off
rem FightingNX: updates itself to the latest version, installs the build tools that are missing, then opens the
rem installer window. Everything is in one block: cmd reads the whole block before running it, so the update may
rem rewrite this file while it runs.
(
    powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\win\bootstrap.ps1"
    if errorlevel 1 (
        echo.
        echo Setup stopped. Read the message above, fix it, then run this file again.
        pause
        exit /b 1
    )
    exit /b 0
)
