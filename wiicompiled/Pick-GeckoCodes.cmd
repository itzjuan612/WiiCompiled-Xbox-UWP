@echo off
powershell.exe -NoProfile -STA -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\pick-gecko-codes.ps1" %*
pause
