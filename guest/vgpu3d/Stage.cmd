@echo off
powershell.exe -NoProfile -ExecutionPolicy RemoteSigned -File "%~dp0Driver.ps1" -Stage
pause
