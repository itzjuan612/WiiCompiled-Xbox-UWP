@echo off
rem MKW100's online server on this PC, for players on other PCs (docs\mkw100\netplay-server.md).
title MKW100 online server
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0scripts\mkw100\host-online-server.ps1" %*
pause
