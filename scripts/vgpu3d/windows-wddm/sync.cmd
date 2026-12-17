@echo off
setlocal
mode COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul
echo SYNC_PROBE > COM1
set VN_PERF=no_semaphore_feedback,no_fence_feedback,no_async_queue_submit
"%~dp0sync.exe" > "%TEMP%\evq-sync.log" 2>&1
set code=%errorlevel%
type "%TEMP%\evq-sync.log" > COM1
echo SYNC_RESULT=%code% > COM1
exit /b %code%
