@echo off
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\my-mii.ps1" %*
if errorlevel 1 pause
