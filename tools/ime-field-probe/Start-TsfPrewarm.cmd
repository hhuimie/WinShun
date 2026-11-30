@echo off
setlocal
for /f %%I in ('powershell.exe -NoProfile -Command "Get-Date -Format yyyyMMdd-HHmmss-ffff"') do set "RUN_ID=%%I"
"%~dp0WinShunImeProbe.exe" --tsf-prewarm --output "%~dp0logs\tsf-prewarm-%RUN_ID%"
if errorlevel 1 pause
