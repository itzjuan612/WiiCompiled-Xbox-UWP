@echo off
rem One line on purpose: the update may replace this file while it runs.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Update-MKW100.ps1" %* & pause & exit /b
