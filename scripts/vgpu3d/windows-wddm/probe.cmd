@echo off
setlocal
cd /d C:\EVQLab || exit /b 2
if not exist vk-readback.exe exit /b 3
if not exist check.spv exit /b 4
mode COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul
echo USER_PROBE >COM1
set VN_PERF=
set VK_LOADER_DEBUG=error
vk-readback.exe check.spv 16 > "%TEMP%\evq-probe.log" 2>&1
set code=%errorlevel%
type "%TEMP%\evq-probe.log" >COM1
echo USER_RESULT=%code% >COM1
exit /b %code%
