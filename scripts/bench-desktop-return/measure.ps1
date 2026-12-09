$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
$s=[IO.Ports.SerialPort]::new('COM1',115200,'None',8,'One')
$s.Open()
$restoreMode=$null
$success=$false
$failure=$null
try {
    Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public static class BenchAwake { [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags); }'
    $awake=[BenchAwake]::SetThreadExecutionState([uint32]2147483651)
    $cfg=Get-Content "$PSScriptRoot\case.json"|ConvertFrom-Json
    $env:VK_DRIVER_FILES="$PSScriptRoot\icd\icd.json"
    $env:VK_ICD_FILENAMES=$env:VK_DRIVER_FILES
    $env:VK_REMOTING_HOST='10.0.2.2'
    $env:VK_REMOTING_PORT=[string]$cfg.port
    foreach ($n in 'EXPERIMENTAL_COHERENT','IVSHMEM','COMMAND_RING','WAIT_COMPLETION','RING_BOUNDARIES','DIRECT_MAP','UPLOAD_LZ4') {
        [Environment]::SetEnvironmentVariable("VK_REMOTING_$n",'1')
    }
    $env:VK_REMOTING_FUSED_READBACK='0'
    $env:VK_REMOTING_INLINE_MASK='15'
    $env:VK_REMOTING_INLINE_FENCES='1'
    $env:VK_REMOTING_ACQUIRE_FUSE='1'
    $env:VK_REMOTING_ACQUIRE_PROBE='1'
    $env:VK_REMOTING_DESKTOP_PRESENT=if($cfg.path -eq 'desktop'){'1'}else{'0'}
    if($cfg.backend -eq 'venus') {
        $display=Get-PnpDevice -Class Display -PresentOnly|Where-Object {$_.InstanceId -like 'PCI\VEN_1AF4&DEV_1050*'}|Select-Object -First 1
        if(!$display){throw 'virtio-gpu display device missing'}
        $driver=(Get-PnpDeviceProperty -InstanceId $display.InstanceId -KeyName DEVPKEY_Device_Driver).Data
        $env:VK_DRIVER_FILES=@((Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$driver").VulkanDriverName)[0]
        $env:VK_ICD_FILENAMES=$env:VK_DRIVER_FILES
    }
    if(!(Test-Path $env:VK_DRIVER_FILES)){throw 'Vulkan driver manifest missing'}
    $s.WriteLine("ICD $env:VK_DRIVER_FILES")
    if($cfg.rfb){$env:BENCH_RFB_OBSERVER='1'}else{Remove-Item Env:BENCH_RFB_OBSERVER -ErrorAction SilentlyContinue}
    $env:SDL_AUDIODRIVER='dummy'
    if($cfg.backend -eq 'venus') {
        $original=(& "$PSScriptRoot\display-mode.exe") -split ' '
        if ($LASTEXITCODE -ne 0){throw 'could not query Venus display'}
        if ($original[0] -ne '1920' -or $original[1] -ne '1080') {
            $restoreMode=$original
            $result=& "$PSScriptRoot\display-mode.exe" 1920 1080 2>&1
            if ($LASTEXITCODE -ne 0){throw "full desktop change failed $result"}
        }
        $s.WriteLine("VENUSDISPLAY original=$($original -join 'x') test=$(& "$PSScriptRoot\display-mode.exe")")
    }
    $folder=Join-Path $env:LOCALAPPDATA ('EVQDesktopBench\'+$cfg.tag)
    New-Item -ItemType Directory -Force $folder|Out-Null
    $s.WriteLine("START $($cfg.tag) path=$($cfg.path) size=$($cfg.width)x$($cfg.height)")
    if ($cfg.app -eq 'probe') {
        $p=Start-Process "$PSScriptRoot\probe.exe" -WorkingDirectory $folder -ArgumentList @($cfg.width,$cfg.height,$cfg.path) -PassThru -RedirectStandardOutput "$folder\out" -RedirectStandardError "$folder\err"
        $null=$p.Handle
        $completed=$p.WaitForExit(180000)
        if(!$completed){$p.Kill();$p.WaitForExit()}

        foreach ($logfile in 'out','err'){foreach($line in Get-Content "$folder\$logfile"){$s.WriteLine($line)}}
        if(!$completed){throw 'probe timed out'}
        if($p.ExitCode -ne 0){throw "probe exit $($p.ExitCode)"}
    } else {
        $current=(& "$PSScriptRoot\display-mode.exe") -split ' '
        if ($LASTEXITCODE -ne 0){throw 'unable to query current Windows mode'}
        $s.WriteLine("WINDOWSDISPLAY $($current[0])x$($current[1])")
        if ($cfg.path -eq 'desktop' -and ([int]$current[0] -lt $cfg.width -or [int]$current[1] -lt $cfg.height)){
            $restoreMode=$current
            $modeResult=& "$PSScriptRoot\display-mode.exe" $cfg.width $cfg.height 2>&1
            if ($LASTEXITCODE -ne 0){throw "mode change failed: $modeResult"}
        }
        Copy-Item "$PSScriptRoot\quake\*" $folder -Recurse -Force
        Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class AppWindow {
 [StructLayout(LayoutKind.Sequential)] public struct R { public int left, top, right, bottom; }
 [StructLayout(LayoutKind.Sequential)] public struct P { public int x, y; }
 [DllImport("user32")] public static extern bool ClientToScreen(IntPtr hwnd, ref P point);
 [DllImport("user32")] public static extern IntPtr WindowFromPoint(P point);
 [DllImport("user32")] public static extern bool GetClientRect(IntPtr hwnd,out R r);
 [DllImport("user32")] public static extern bool SetProcessDPIAware();
 [DllImport("user32")] public static extern bool SetForegroundWindow(IntPtr hwnd);
}
"@
        [void][AppWindow]::SetProcessDPIAware()
        $env:VK_LAYER_PATH="$PSScriptRoot\layer"
        $env:VK_INSTANCE_LAYERS='VK_LAYER_LOCAL_pair_present'
        $argsGame="-window -width $($cfg.width) -height $($cfg.height) -nosound -nojoy -condebug"
        if ($cfg.width -ge 1920){$argsGame+=" +vid_borderless 1 +vid_describecurrentmode"}
        $p=Start-Process "$folder\vkQuake.exe" -ArgumentList $argsGame -WorkingDirectory $folder -PassThru -RedirectStandardOutput "$folder\out" -RedirectStandardError "$folder\err"
        $found=$false;$info=$false
        for($i=0;$i -lt 180;$i++) {
            Start-Sleep -Milliseconds 600
            $p.Refresh()
            if($p.HasExited){break}
            if(!$info -and $p.MainWindowHandle -ne 0) {
                $r=[AppWindow+R]::new()
                [void][AppWindow]::GetClientRect($p.MainWindowHandle,[ref]$r)
                if($r.right -gt 200 -and $p.MainWindowTitle -match 'Quake') {
                    [void][AppWindow]::SetForegroundWindow($p.MainWindowHandle)
                    $pt=[AppWindow+P]::new()
                    [void][AppWindow]::ClientToScreen($p.MainWindowHandle,[ref]$pt)
                    $center=$pt
                    $center.x+=[int]($r.right/2);$center.y+=[int]($r.bottom/2)
                    $owner=[AppWindow]::WindowFromPoint($center)
                    $s.WriteLine("GAMEHWND pid=$($p.Id) hwnd=$($p.MainWindowHandle) title=$($p.MainWindowTitle) client=$($r.right)x$($r.bottom) origin=$($pt.x),$($pt.y) windowAtCenter=$owner")
                    $info=$true
                }
            }
            $logs=@(Get-ChildItem $folder -Recurse -Filter qconsole.log)+@(Get-Item "$folder\out","$folder\err")
            $match=Select-String -Path $logs.FullName -Pattern '969 frames\s+[0-9.]+ seconds\s+[0-9.]+ fps' | Select-Object -First 1
            if($match){$s.WriteLine("TIMED $($match.Line)");$found=$true;break}
        }
        if(!$p.HasExited){$p.Kill();$p.WaitForExit()}
        $logs=@(Get-ChildItem $folder -Recurse -Filter qconsole.log)+@(Get-Item "$folder\out","$folder\err")
        foreach($line in Select-String -Path $logs.FullName -Pattern 'Video mode|Vendor:|Device:|Vulkan|failed|fatal|error|resolution|Video initialized'){$s.WriteLine("GAME $($line.Line)")}
        if(!$found){throw 'timedemo result missing'}
        $timing=Get-Content "$folder\pair-present.txt"
        $s.WriteLine("GAMESWAP $($timing[0])")
        $s.WriteLine("GAMETICKS $($timing[1])")
        if ($timing[0] -notmatch "extent=$($cfg.width)x$($cfg.height) " -or $timing[0] -notmatch 'recreated=0 failed=0'){throw 'no complete measured swapchain'}
    }
    $success=$true
} catch {$failure="$_"} finally {
    if ($awake){[void][BenchAwake]::SetThreadExecutionState([uint32]2147483648)}
    if ($restoreMode) {
        $restored=& "$PSScriptRoot\display-mode.exe" $restoreMode[0] $restoreMode[1] 2>&1
        if ($LASTEXITCODE -ne 0){$failure="restore mode failed: $restored"}
    }
    if ($success -and !$failure){$s.WriteLine('DONE')}else{$s.WriteLine("FAILED $failure")}
    $s.Dispose()
}
