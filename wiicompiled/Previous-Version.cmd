@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\previous-version.ps1" %*
pause
