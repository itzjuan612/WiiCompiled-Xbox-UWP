@echo off
rem Experimental: Retro Rewind with Item Fever's items (docs\mkw100\rr-item-fever.md). Offline only.
set "EXE=RetroRewindItemFever.exe"
if not exist "%~dp0play-rr-if\%EXE%" if exist "%~dp0play-rr-if\RetroRewind.exe" set "EXE=RetroRewind.exe"
if not exist "%~dp0play-rr-if\%EXE%" goto install
cd /d "%~dp0play-rr-if"
start "MKW100 Retro Rewind + Item Fever items" %EXE%
exit /b 0

:install
echo Retro Rewind with Item Fever's items is not installed yet.
echo Installing asks for your folders and then builds it, about half an hour the first time.
choice /c YN /m "Install it now"
if errorlevel 2 exit /b 1
call "%~dp0Install-MKW100.cmd" -AskItemFeverItems
if not exist "%~dp0play-rr-if\RetroRewindItemFever.exe" exit /b 1
echo Start Play-RetroRewindItemFever.cmd again to play.
pause
