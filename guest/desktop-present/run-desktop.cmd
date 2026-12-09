@echo off
setlocal
if "%~1"=="" (
  echo Usage: run-desktop.cmd program.exe [arguments]
  exit /b 2
)
if not exist "%~dp0run-transport.cmd" (
  echo Place run-desktop.cmd beside run-transport.cmd and the patched ICD manifest. 1>&2
  exit /b 2
)
set "VK_REMOTING_DESKTOP_PRESENT=1"
"%~dp0run-transport.cmd" %*
