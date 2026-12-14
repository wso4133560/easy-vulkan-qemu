@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem Windows x64 experimental WDDM guest only. This profile is independent of normal Edge.
set "edge=%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe"
if not exist "%edge%" set "edge=%ProgramFiles%\Microsoft\Edge\Application\msedge.exe"
if not exist "%edge%" (
    echo Microsoft Edge was not found. 1>&2
    exit /b 1
)
if not defined LOCALAPPDATA exit /b 2
set "EVQ_AV1_BACKEND=venus"
set "EVQ_AV1_OUTPUT=queued"
set "EVQ_AV1_TRACE=0"
set "EVQ_WINDOW_BLT=reserve"
start "" "%edge%" --user-data-dir="%LOCALAPPDATA%\EasyVulkanQemu\EdgeVideo" --no-first-run --no-default-browser-check --disable-features=DirectCompositionSoftwareOverlays,msEntityExtraction --new-window
exit /b %errorlevel%
