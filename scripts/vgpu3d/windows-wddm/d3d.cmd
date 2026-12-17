@echo off
setlocal
mode COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul
echo D3D_PROBE > COM1
if /i "%1"=="--draw-repeat" echo DRAW_REPEAT > COM1
set DXVK_LOG_LEVEL=info
set "DXVK_LOG_PATH=%TEMP%\evqdx-%RANDOM%"
mkdir "%DXVK_LOG_PATH%" || exit /b 2
set VK_LOADER_DEBUG=error
"%~dp0d3d.exe" %1 > "%TEMP%\evq-d3d.log" 2>&1
set code=%errorlevel%
type "%TEMP%\evq-d3d.log" > COM1
for %%f in ("%DXVK_LOG_PATH%\*.log") do type "%%f" > COM1
echo D3D_RESULT=%code% > COM1
exit /b %code%
