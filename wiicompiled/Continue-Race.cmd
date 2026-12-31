@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\continue-race.ps1" %*
if errorlevel 1 pause
