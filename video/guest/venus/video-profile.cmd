@echo off
setlocal EnableExtensions DisableDelayedExpansion
rem Opt-in for the Windows test guest. Never edit the Edge profile or its command line.
set "EVQ_PROFILE_ACTION=status"
if /i "%~1"=="enable" set "EVQ_PROFILE_ACTION=enable"
if /i "%~1"=="disable" set "EVQ_PROFILE_ACTION=disable"
if /i "%~1"=="status" goto run
if not "%~1"=="" if "%EVQ_PROFILE_ACTION%"=="status" exit /b 2
:run
powershell.exe -NoProfile -NonInteractive -Command ^
 "$ErrorActionPreference='Stop'; $op=$env:EVQ_PROFILE_ACTION;" ^
 "$target=[ordered]@{EVQ_AV1_BACKEND='venus';EVQ_AV1_OUTPUT='queued';EVQ_AV1_PLANES='packed';EVQ_WINDOW_BLT='adaptive';EVQ_AV1_TRACE='0'};" ^
 "$marker='EVQ_VIDEO_PROFILE'; $id='venus-12580-v1'; $owner=[Environment]::GetEnvironmentVariable($marker,'User');" ^
 "$conflicts=@(); $missing=@(); $existing=@(); foreach($k in $target.Keys){" ^
 "  $v=[Environment]::GetEnvironmentVariable($k,'User'); if($null -eq $v){ $missing+=$k; if($null -ne [Environment]::GetEnvironmentVariable($k,'Machine')){ $conflicts+=$k } }" ^
 "  else{ $existing+=$k; if($v -cne $target[$k]){ $conflicts+=$k } } }" ^
 "if($op -eq 'status'){if($owner -ceq $id -and !$missing.Count -and !$conflicts.Count){'Enabled'}elseif($null -eq $owner){'Not managed'}else{'Changed or incomplete'};exit 0};" ^
 "if($op -eq 'enable'){" ^
 " if($owner -ceq $id -and !$missing.Count -and !$conflicts.Count){'Already enabled';exit 0};" ^
 " if($null -ne $owner -or $existing.Count -or $conflicts.Count){throw 'Existing driver settings detected. No changes made.'};" ^
 " $done=@(); try{foreach($k in $target.Keys){[Environment]::SetEnvironmentVariable($k,$target[$k],'User');$done+=$k};[Environment]::SetEnvironmentVariable($marker,$id,'User')}" ^
 " catch{foreach($k in $done){[Environment]::SetEnvironmentVariable($k,$null,'User')};throw};'Enabled'" ^
 "}elseif($op -eq 'disable'){" ^
 " if($owner -cne $id){'No managed profile. No changes made.';exit 0};" ^
 " foreach($k in $existing){if($conflicts -contains $k){Write-Warning ('Preserving changed value for '+$k)}else{[Environment]::SetEnvironmentVariable($k,$null,'User')}};" ^
 " [Environment]::SetEnvironmentVariable($marker,$null,'User');'Disabled'" ^
 "};'Sign out and sign in again to apply the change to all guest processes.'"
exit /b %errorlevel%
