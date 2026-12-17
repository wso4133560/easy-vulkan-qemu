@echo off
setlocal
mode COM1: BAUD=115200 PARITY=N DATA=8 STOP=1 >nul
echo SCENE_PROBE %1 > COM1
set DXVK_LOG_LEVEL=warn
set "DXVK_LOG_PATH=%TEMP%\scene-%RANDOM%"
mkdir "%DXVK_LOG_PATH%" || exit /b 2
"%~dp0scene.exe" %1 > "%TEMP%\evq-scene.log" 2>&1
set code=%errorlevel%
type "%TEMP%\evq-scene.log" >COM1
for %%f in ("%DXVK_LOG_PATH%\*.log") do type "%%f" > COM1
echo SCENE_RESULT=%code% >COM1
exit /b %code%
