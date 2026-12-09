$ErrorActionPreference = 'Stop'
$job = Get-Content "$PSScriptRoot\case.json" -Raw | ConvertFrom-Json
$serial = [IO.Ports.SerialPort]::new('COM1',115200,'None',8,'One')
$serial.Open()
$process = $null

function EmitFile([string]$kind,[string]$path) {
    $source = [IO.File]::Open($path,[IO.FileMode]::Open,[IO.FileAccess]::Read,[IO.FileShare]::ReadWrite)
    $copy = [IO.MemoryStream]::new()
    try {$source.CopyTo($copy); $bytes = $copy.ToArray()}
    finally {$source.Dispose(); $copy.Dispose()}
    $memory = [IO.MemoryStream]::new()
    $gzip = [IO.Compression.GZipStream]::new($memory,[IO.Compression.CompressionMode]::Compress,$true)
    $gzip.Write($bytes,0,$bytes.Length)
    $gzip.Dispose()
    $encoded = [Convert]::ToBase64String($memory.ToArray())
    $captured=$false
    for ($i=0; $i -lt $encoded.Length; $i+=4096) {
        $serial.WriteLine("BLOB $kind " + $encoded.Substring($i,[Math]::Min(4096,$encoded.Length-$i)))
    }
    $memory.Dispose()
}

try {
    $folder = "C:\q2bench\" + [guid]::NewGuid().ToString('N').Substring(0,8)
    New-Item -ItemType Directory -Path $folder -Force | Out-Null
    Copy-Item "$PSScriptRoot\quake2\*" -Destination $folder -Recurse -Force
    Get-CimInstance Win32_VideoController | ForEach-Object { $serial.WriteLine("DISPLAY $($_.Name) code=$($_.ConfigManagerErrorCode) driver=$($_.DriverVersion)") }
    if ($job.backend -eq 'easy') {
        $env:VK_DRIVER_FILES = "$PSScriptRoot\ring2\icd.json"
        $env:VK_REMOTING_HOST = '10.0.2.2'
        $env:VK_REMOTING_PORT = [string]$job.port
        foreach ($flag in 'EXPERIMENTAL_COHERENT','IVSHMEM','COMMAND_RING','RING_BOUNDARIES','WAIT_COMPLETION','DIRECT_MAP','UPLOAD_LZ4') {
            [Environment]::SetEnvironmentVariable("VK_REMOTING_$flag",'1')
        }
        $env:VK_REMOTING_FUSED_READBACK = '0'
        if ($job.mode -eq 'profile') {
            $env:VK_REMOTING_FENCE_TIMINGS='1'
            $env:VK_REMOTING_ACQUIRE_STATS='1'
        }
    } else {
        $dev = Get-PnpDevice -Class Display -PresentOnly | Where-Object {$_.InstanceId -like 'PCI\VEN_1AF4&DEV_1050*'} | Select-Object -First 1
        $key = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Driver).Data
        $env:VK_DRIVER_FILES = @((Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$key").VulkanDriverName)[0]
    }
    if (!(Test-Path $env:VK_DRIVER_FILES)) {throw "Missing ICD $env:VK_DRIVER_FILES"}
    $env:VK_ICD_FILENAMES=$env:VK_DRIVER_FILES
    $serial.WriteLine("ICD $env:VK_DRIVER_FILES")
    if ($job.mode -eq 'capture') {$env:Q2_BENCH_CAPTURE='1'}
    if ($job.mode -eq 'profile') {
        $env:VK_LAYER_PATH="$PSScriptRoot\layer"
        $env:VK_INSTANCE_LAYERS='VK_LAYER_LOCAL_quake_profile'
    }
    $argsText = '+set vid_ref vk +set logfile 2 +set vid_fullscreen 0 +set vk_mode 3 +set vk_msaa 0 +set vk_vsync 0 +set s_initsound 0 +set cd_nocd 1 +set timedemo 1 +set fixedtime 100 +demomap q2demo1.dm2'
    $process=Start-Process "$folder\quake2.exe" -WorkingDirectory $folder -ArgumentList $argsText -RedirectStandardError "$folder\stderr.log" -PassThru
    $serial.WriteLine("Q2 BEGIN $($job.tag) pid=$($process.Id)")
    $log="$folder\baseq2\qconsole.log"
    $captured=$false
    for ($i=0; $i -lt 600; $i++) {
        Start-Sleep -Milliseconds 500
        if ($job.mode -eq 'capture' -and !$captured -and (Test-Path "$folder\capture.ready")) {
            $checkpoint=(Get-Content "$folder\capture.ready").Trim()
            $serial.WriteLine("Q2 CAPTURE_READY $($job.tag) $checkpoint")
            if ($job.backend -eq 'venus') {
                Add-Type -AssemblyName System.Drawing
                Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class Q2Screen {
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr hwnd, ref System.Drawing.Point origin);
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hwnd, out System.Drawing.Rectangle rect);
}
"@ -ReferencedAssemblies System.Drawing
                [void][Q2Screen]::SetProcessDPIAware()
                $process.Refresh()
                $point=New-Object Drawing.Point
                $rect=New-Object Drawing.Rectangle
                if (![Q2Screen]::ClientToScreen($process.MainWindowHandle,[ref]$point) -or ![Q2Screen]::GetClientRect($process.MainWindowHandle,[ref]$rect)) {throw 'Window dimensions unavailable'}
                if ($rect.Width -ne 640 -or $rect.Height -ne 480) {throw "Unexpected capture rect $rect"}
                $bmp=[Drawing.Bitmap]::new(640,480)
                $gfx=[Drawing.Graphics]::FromImage($bmp)
                $gfx.CopyFromScreen($point,[Drawing.Point]::Empty,$bmp.Size)
                $bmp.Save("$folder\capture.png",[Drawing.Imaging.ImageFormat]::Png)
                $gfx.Dispose()
                $bmp.Dispose()
            }
            $captured=$true
        }
        if ((Test-Path "$folder\timedemo.csv") -and (Test-Path $log) -and (Select-String -Quiet -Path $log -Pattern '[1-9]\d{2} frames, .* fps')) {break}
        $process.Refresh()
        if ($process.HasExited -or ($i -gt 12 -and $process.MainWindowTitle -match 'error|\u9519\u8bef')) {break}
    }
    if (Test-Path $log) {
        Get-Content $log | Where-Object {$_ -match 'deviceName:|resolution:|presentMode:|frames,|Wrote quake|VK_ERROR|error|fatal|Loading ref_|ref_vk|Vulkan instance|Could not|failed to|present mode'} | ForEach-Object {$serial.WriteLine("GAME $_")}
        EmitFile 'console' $log
    }
    if (Test-Path "$folder\stderr.log") {EmitFile 'stderr' "$folder\stderr.log"}
    if (!(Test-Path "$folder\timedemo.csv")) {
        $serial.WriteLine("WINDOW $($process.MainWindowTitle) exited=$($process.HasExited) exit=$($process.ExitCode) folder=$folder")
        Add-Type -AssemblyName UIAutomationClient
        Add-Type -AssemblyName UIAutomationTypes
        $root=[Windows.Automation.AutomationElement]::RootElement
        $filter=[Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::ProcessIdProperty,$process.Id)
        foreach($w in $root.FindAll([Windows.Automation.TreeScope]::Children,$filter)) {
            foreach($c in $w.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)) {if($c.Current.Name){$serial.WriteLine("WINDOW $($c.Current.Name)")}}
        }
        throw "Replay did not complete"
    }
    EmitFile 'frames' "$folder\timedemo.csv"
    if ($job.mode -eq 'capture' -and !$captured) {throw 'Missing exact replay checkpoint'}
    if ($job.mode -eq 'capture' -and $job.backend -eq 'venus') {EmitFile 'capture' "$folder\capture.png"}
    if ($job.mode -eq 'profile') {Get-Content "$folder\vk-api-profile.tsv" | ForEach-Object {$serial.WriteLine("API $_")}}
    if (!$process.HasExited) {Stop-Process -Id $process.Id; $process.WaitForExit()}
    $serial.WriteLine("Q2 EXIT $($job.tag) pid=$($process.Id)")
    $serial.WriteLine("Q2 DONE $($job.tag)")
} catch {
    $serial.WriteLine("Q2 ERROR $($job.tag) $_")
} finally {
    if ($process -and !$process.HasExited) {Stop-Process -Id $process.Id}
    $serial.Dispose()
}
