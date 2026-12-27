@echo off
rem Sets the large-address flag in gta_sa.exe (4 GB instead of 2 GB). See set-laa.ps1 for what it does.
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0set-laa.ps1" %*
echo.
pause
