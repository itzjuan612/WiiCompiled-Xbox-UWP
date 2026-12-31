@echo off
rem MKW100 with the game's own online pages (Nintendo WFC -> Worldwide), through an online server.
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\play-online.ps1" %*
if errorlevel 1 pause
