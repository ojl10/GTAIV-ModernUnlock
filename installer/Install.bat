@echo off
setlocal
title GTAIV.ModernUnlock - One-Click Installer
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0installer\Install-GTAIV-ModernUnlock.ps1" %*
echo.
pause
