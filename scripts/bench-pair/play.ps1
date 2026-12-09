$ErrorActionPreference = 'Stop'
$serial = [IO.Ports.SerialPort]::new('COM1',115200,'None',8,'One')
$serial.Open()
try {
    $config = Get-Content "$PSScriptRoot\case.json" -Raw | ConvertFrom-Json
    $tag = $config.tag
    $serial.WriteLine("PAIR BEGIN $tag")
    Add-Type -TypeDefinition 'using System.Runtime.InteropServices; public class PairAwake { [DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint flags); }'
    $awake = [PairAwake]::SetThreadExecutionState([uint32]2147483651)
    if (!$awake) {throw 'SetThreadExecutionState failed'}
    if ($config.width -ge 1920) {
        & "$PSScriptRoot\display-mode.exe" --list | ForEach-Object {$serial.WriteLine("MODE $_")}
        $modeLine = (& "$PSScriptRoot\display-mode.exe")
        if ($modeLine -notmatch '^current (\d+) (\d+) (\d+)$') {throw "unknown mode $modeLine"}
        $oldMode = @($Matches[1],$Matches[2],$Matches[3])
        $result = & "$PSScriptRoot\display-mode.exe" 1920 1080
        $serial.WriteLine("DESKTOP $($result -join ' / ')")
    }
    $folder = Join-Path $env:LOCALAPPDATA ("VGPU3DBench\pair-" + $config.session + "\" + $tag)
    New-Item -ItemType Directory $folder -ErrorAction Stop | Out-Null
    Copy-Item "$PSScriptRoot\quake\*" $folder -Recurse -Force
    Get-CimInstance Win32_VideoController | ForEach-Object {$serial.WriteLine("DISPLAY $($_.Name) code=$($_.ConfigManagerErrorCode) driver=$($_.DriverVersion) desktop=$($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)")}
    if ($config.backend -eq 'easy') {
        $env:VK_DRIVER_FILES = "$PSScriptRoot\ring2\icd.json"
        $env:VK_REMOTING_HOST = if ($config.host) { $config.host } else { '10.0.2.2' }
        $env:VK_REMOTING_PORT = [string]$config.port
        foreach ($n in 'EXPERIMENTAL_COHERENT','IVSHMEM','COMMAND_RING','RING_BOUNDARIES','WAIT_COMPLETION','DIRECT_MAP','UPLOAD_LZ4','INLINE_FENCES','ACQUIRE_FUSE','ACQUIRE_PROBE'){
            [Environment]::SetEnvironmentVariable("VK_REMOTING_$n",'1')
        }
        $env:VK_REMOTING_INLINE_MASK = '15'
        $env:VK_REMOTING_FUSED_READBACK = '0'
    } else {
        $dev = Get-PnpDevice -Class Display -PresentOnly | Where-Object {$_.InstanceId -like 'PCI\VEN_1AF4&DEV_1050*'} | Select-Object -First 1
        $key = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Driver).Data
        $env:VK_DRIVER_FILES = @((Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$key").VulkanDriverName)[0]
    }
    if (!(Test-Path $env:VK_DRIVER_FILES)) {throw "invalid ICD $env:VK_DRIVER_FILES"}
    $env:VK_ICD_FILENAMES = $env:VK_DRIVER_FILES
    $env:SDL_AUDIODRIVER = 'dummy'
    $env:VK_LAYER_PATH = "$PSScriptRoot\layer"
    $env:VK_INSTANCE_LAYERS = 'VK_LAYER_LOCAL_pair_present'
    $serial.WriteLine("ICD $env:VK_DRIVER_FILES")
    $stdout = Join-Path $folder 'out.txt'
    $stderr = Join-Path $folder 'err.txt'
    $argsGame = "-window -width $($config.width) -height $($config.height) -nosound -nojoy -condebug"
    if ($config.width -ge 1920) {$argsGame += " +vid_borderless 1 +vid_describecurrentmode"}
    $p = Start-Process "$folder\vkQuake.exe" -ArgumentList $argsGame -WorkingDirectory $folder -PassThru -RedirectStandardOutput $stdout -RedirectStandardError $stderr
    try {
        $matched = $false
        for ($i=0; $i -lt 110; $i++) {
            Start-Sleep -Milliseconds 1000
            $logs = @(Get-ChildItem $folder -Recurse -Filter qconsole.log) + @(Get-Item $stdout,$stderr)
            $matched = Select-String -LiteralPath $logs.FullName -Pattern '969 frames\s+[0-9.]+ seconds\s+[0-9.]+ fps' | Select-Object -First 1
            $p.Refresh()
            if (!$measuredWindow -and $p.MainWindowHandle -ne 0) {
                $win = (& "$PSScriptRoot\display-mode.exe" --window $p.MainWindowHandle.ToInt64())
                $serial.WriteLine("WINDOW $win")
                $measuredWindow = $true
            }
            if ($matched -or $p.HasExited) {break}
        }
    } finally {
        if (!$p.HasExited) {$p.Kill();$p.WaitForExit()}
    }
    $logs | ForEach-Object {Get-Content $_.FullName | Where-Object {$_ -match 'Device:|Vendor:|Using Vulkan|frames\s+[0-9.]+ seconds|failed|error|fatal'} | ForEach-Object {$serial.WriteLine("GAME $_")}}
    if (!$matched) {throw 'missing game timedemo'}
    if (!(Test-Path "$folder\pair-present.txt")) {
        $logs | ForEach-Object {Get-Content $_.FullName -Tail 70 | ForEach-Object {$serial.WriteLine("DETAIL $_")}}
    }
    if (Test-Path "$folder\pair-gpu.txt"){
        Get-Content "$folder\pair-gpu.txt" | ForEach-Object {$serial.WriteLine("GPU $_")}
    }
    $lines = Get-Content "$folder\pair-present.txt"
    $serial.WriteLine("FRAME $($lines[0])")
    $serial.WriteLine("TICKS $($lines[1])")
    $completed = $true
} catch {
    $problem = "$_"
} finally {
    if ($oldMode) {
        $restored = & "$PSScriptRoot\display-mode.exe" @oldMode
        $serial.WriteLine("RESTORE $($restored -join ' / ')")
        if ($LASTEXITCODE -ne 0) {$problem = 'desktop restore failed'}
    }
    if ($awake) {[PairAwake]::SetThreadExecutionState([uint32]2147483648) | Out-Null}
    if ($completed -and !$problem) {$serial.WriteLine("PAIR DONE $tag")}
    else {$serial.WriteLine("PAIR ERROR $tag $problem")}
    $serial.Dispose()
}
