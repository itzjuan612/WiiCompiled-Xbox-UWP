@echo off
set "EXE=ItemFever.exe"
if not exist "%~dp0play-if\%EXE%" if exist "%~dp0play-if\RetroRewind.exe" set "EXE=RetroRewind.exe"
if not exist "%~dp0play-if\%EXE%" (
  echo Run Install-MKW100.cmd with Item Fever first: Install-MKW100.cmd -ItemFever "D:\path\to\item-fever"
  pause
  exit /b 1
)
cd /d "%~dp0play-if"
start "MKW100 Item Fever" %EXE%
