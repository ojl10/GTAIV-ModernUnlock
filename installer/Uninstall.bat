@echo off
setlocal
title GTAIV.ModernUnlock - Uninstaller
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0installer\Install-GTAIV-ModernUnlock.ps1" -Uninstall %*
echo.
pause
