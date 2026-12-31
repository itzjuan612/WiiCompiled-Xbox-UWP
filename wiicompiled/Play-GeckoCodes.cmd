@echo off
if not exist "%~dp0play-gecko\GeckoCodes.exe" (
  echo Run Install-MKW100.cmd with your code list first: Install-MKW100.cmd -GeckoCodes "D:\path\to\codes.txt"
  pause
  exit /b 1
)
cd /d "%~dp0play-gecko"
start "MKW100 Gecko codes" GeckoCodes.exe
