@echo off
setlocal
for /f %%I in ('powershell.exe -NoProfile -Command "Get-Date -Format yyyyMMdd-HHmmss-ffff"') do set "RUN_ID=%%I"
"%~dp0WinShunImeProbe.exe" --output "%~dp0logs\default-%RUN_ID%"
if errorlevel 1 pause
