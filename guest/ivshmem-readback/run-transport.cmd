@echo off
setlocal
if "%~1"=="" (
  echo Usage: run-transport.cmd program.exe [arguments]
  exit /b 2
)
if not defined VK_REMOTING_HOST set "VK_REMOTING_HOST=10.0.2.2"
if not defined VK_REMOTING_PORT set "VK_REMOTING_PORT=24675"
set "VK_DRIVER_FILES=%~dp0icd.json"
set "VK_ICD_FILENAMES=%VK_DRIVER_FILES%"
set "VK_REMOTING_IVSHMEM=1"
set "VK_REMOTING_EXPERIMENTAL_COHERENT=1"
set "VK_REMOTING_FUSED_READBACK=0"
set "VK_REMOTING_COMMAND_RING=1"
set "VK_REMOTING_DIRECT_MAP=1"
set "VK_REMOTING_WAIT_COMPLETION=1"
%*
exit /b %ERRORLEVEL%
