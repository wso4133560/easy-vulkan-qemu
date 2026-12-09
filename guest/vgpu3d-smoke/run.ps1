[CmdletBinding()]
param(
    [string]$OutputDirectory = (Join-Path $env:TEMP ('vgpu3d-smoke-' + [guid]::NewGuid().ToString('N'))),
    [switch]$DisplayWake,
    [string]$SerialPort
)
$ErrorActionPreference = 'Stop'
if (-not [Environment]::Is64BitProcess) { throw 'Run in the interactive x64 PowerShell session.' }
if (Test-Path $OutputDirectory) { throw "Results directory already exists: $OutputDirectory" }
$null = New-Item -ItemType Directory $OutputDirectory
$results = @()
$serial = $null
function Log([string]$message) {
    Write-Host $message
    Add-Content -LiteralPath (Join-Path $OutputDirectory 'run.log') -Value $message -Encoding UTF8
    if ($serial) { $serial.WriteLine($message) }
}
function RunCase($name, $exe, $argsList, $expected, $route, [int]$seconds = 90) {
    $path = Join-Path $PSScriptRoot $exe
    $stdout = Join-Path $OutputDirectory "$name.stdout"
    $stderr = Join-Path $OutputDirectory "$name.stderr"
    $lines = ''
    $status = 'FAIL'
    $rc = $null
    $reason = $null
    $hash = $null
    try {
        $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $path).Hash
        if ($hash -ne $manifest[$exe]) { throw "Missing or mismatched hash for $exe." }
        $options = @{FilePath=$path; WorkingDirectory=$PSScriptRoot; PassThru=$true; NoNewWindow=$true; RedirectStandardOutput=$stdout; RedirectStandardError=$stderr}
        if ($argsList.Count) { $options.ArgumentList = $argsList }
        Log "BEGIN $name $(Get-Date -Format o)"
        $process = Start-Process @options
        $null = $process.Handle
        if (-not $process.WaitForExit(1000 * $seconds)) {
            try { $process.Kill(); $process.WaitForExit() } catch {}
            throw "Timed out after $seconds seconds."
        }
        $rc = $process.ExitCode
        $lines = "$([IO.File]::ReadAllText($stdout))"
        $reason = 'completed'
        foreach ($pattern in $expected) {
            if ($lines -notmatch $pattern) { $reason = "missing evidence '$pattern'"; break }
        }
        if ($rc -ne 0 -or $lines -match '\[FAIL\]|RESULT: FAIL') { $reason = 'executable failure' }
        if ($reason -eq 'completed') {
            if (-not $driverOK) { $reason = 'release display driver not active' }
            elseif ($name -match '^dxr_(.+)$' -and -not @($script:results | Where-Object { $_.test -eq $name.Replace('dxr_', 'caps_') -and $_.result -eq 'PASS' }).Count) { $reason = 'default D3D12 hardware adapter not confirmed' }
            elseif ($route -and $lines -notmatch $route) { $reason = 'vgpu3d adapter identity unconfirmed' }
            else { $status = 'PASS' }
        }
    } catch { $reason = $_.Exception.Message }
    foreach ($f in $stdout, $stderr) {
        if (Test-Path $f) { Get-Content $f | Select-Object -First 90 | ForEach-Object { Log "TRACE $name $_" } }
    }
    $script:results += [pscustomobject]@{test=$name; result=$status; exitCode=$rc; reason=$reason; sha256=$hash}
    ConvertTo-Json -InputObject @($script:results) | Set-Content (Join-Path $OutputDirectory 'results.json') -Encoding UTF8
    Log "CASE $name $status exit=$rc $reason"
}
try {
    if ($SerialPort) { $serial = New-Object IO.Ports.SerialPort $SerialPort,115200,'None',8,'One'; $serial.Open() }
    $manifest = @{}
    foreach ($line in Get-Content (Join-Path $PSScriptRoot 'SHA256SUMS')) {
        if ($line -notmatch '^([a-f0-9]{64})  ([a-z0-9_]+\.exe)$') { throw "Invalid hash manifest entry: $line" }
        $manifest[$Matches[2]] = $Matches[1]
    }
    $controllers = @(Get-CimInstance Win32_VideoController)
    foreach ($v in $controllers) { Log "DISPLAY $($v.Name) code=$($v.ConfigManagerErrorCode) version=$($v.DriverVersion) pnp=$($v.PNPDeviceID)" }
    $driverOK = @($controllers | Where-Object { $_.Name -match 'vgpu.*VirtIO.*3D' -and $_.PNPDeviceID -like 'PCI\VEN_1AF4&DEV_1050*' -and $_.ConfigManagerErrorCode -eq 0 -and $_.DriverVersion -eq '1.0.26340.12530' }).Count -gt 0
    foreach ($scope in 'Process','User','Machine') {
        foreach ($name in 'VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_ADD_DRIVER_FILES','VK_LOADER_DRIVERS_SELECT','VK_LOADER_DRIVERS_DISABLE','CLTEST_DEVICE') {
            $value = [Environment]::GetEnvironmentVariable($name,$scope)
            if ($value) { Log "ENV $scope $name=$value"; if ($scope -eq 'Process') { throw "Default route requires unset $name." } }
        }
    }
    foreach ($arch in 'System32','SysWOW64') {
        foreach ($dll in 'vulkan-1.dll','OpenCL.dll','DirectML.dll') {
            $p = Join-Path "$env:SystemRoot\$arch" $dll
            if (Test-Path $p) { Log "RUNTIME $arch/$dll $((Get-Item $p).VersionInfo.FileVersion) $((Get-FileHash $p).Hash)" }
            else { Log "RUNTIME $arch/$dll absent" }
        }
    }
    $dev = Get-PnpDevice -Class Display -PresentOnly | Where-Object InstanceId -like 'PCI\VEN_1AF4&DEV_1050*' | Select-Object -First 1
    if ($dev) {
        $driver = (Get-PnpDeviceProperty -InstanceId $dev.InstanceId -KeyName DEVPKEY_Device_Driver).Data
        $value = Get-ItemProperty "HKLM:\SYSTEM\CurrentControlSet\Control\Class\$driver"
        foreach ($k in 'UserModeDriverName','UserModeDriverNameWoW','VulkanDriverName','VulkanDriverNameWow','OpenGLDriverName','OpenGLDriverNameWow','OpenCLDriverName') { Log "DRIVERKEY $k=$($value.$k -join ',')" }
    }
    foreach ($key in 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers','HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers') {
        if (Test-Path $key) { $item = Get-Item $key; foreach ($n in $item.GetValueNames()) { Log "LEGACY $key $n=$($item.GetValue($n))" } }
    }
    $mods = @(Get-Process dwm -ErrorAction SilentlyContinue | Where-Object SessionId -eq (Get-Process -Id $PID).SessionId | ForEach-Object { try { $_.Modules | Where-Object ModuleName -match '^(vgpu_d3d11|dxvk_d3d11|vulkan_virtio)\.dll$' | ForEach-Object FileName } catch {} })
    Log "DWM_MODULES $($mods -join ',')"
    $adapter = '(?im)adapter:[^\r\n]*(vgpu|virtio)'
    foreach ($a in 'x86_64','i686') {
        RunCase "d3d9_$a" "d3d9_$a.exe" @('2') @('\[PASS\] readback pixel','\[PASS\] window pixel') $adapter
        RunCase "d3d10_$a" "d3d10_$a.exe" @() @('\[PASS\] D3D10 clear/readback') $adapter
        RunCase "d3d11_$a" "d3d11_$a.exe" @() @('\[PASS\] triangle pixel','\[PASS\] clear pixel') $adapter
        RunCase "d3d12_$a" "d3d12_$a.exe" @('present') @('\[PASS\] readback pixel','\[PASS\] presented') $adapter
        RunCase "gl_$a" "gl_$a.exe" @() @('\[PASS\] triangle and clear','GL_VERSION\s*=') '(?im)GL_RENDERER\s*=[^\r\n]*(venus|virtio)'
        RunCase "vk_$a" "vk_$a.exe" @() @('\[PASS\] all \d+ GPU results correct','RESULT: all checks passed') '(?im)device:.*Virtio-GPU Venus'
        RunCase "caps_$a" "caps_$a.exe" @() @('featureLevel=0x','shaderModel=0x','raytracingTier=0x') $adapter
        RunCase "dxr_$a" "dxr_$a.exe" @() @('RaytracingTier = 0xb','\[PASS\] DXR pipeline .*4096 of 4096 rays correct','\[PASS\] DXR 1.1 inline RayQuery .*4096 of 4096 rays correct','RESULT: PASS') ''
        RunCase "vkrt_$a" "vkrt_$a.exe" @() @('\[PASS\] ray query .*4096 of 4096 rays correct','\[PASS\] ray tracing pipeline: 4096 of 4096 rays correct','RESULT: PASS') '(?im)device:.*Virtio-GPU Venus'
    }
    RunCase 'cl_x86_64' 'cl_x86_64.exe' @() @('\[PASS\] vector add of 1048576 floats: 0 mismatches','\[PASS\] consistency checks') '(?im)device 0:.*(virtio|venus)'
    RunCase 'clversion_x86_64' 'caps_x86_64.exe' @('cl') @('CL_DEVICE_VERSION=OpenCL ') '(?im)device:.*(virtio|venus)'
    RunCase 'dml_x86_64' 'dml_x86_64.exe' @() @('\[PASS\] DirectML element-wise add of 65536 floats: 0 mismatches') $adapter
    $dwmPid = (Get-Process dwm | Where-Object SessionId -eq (Get-Process -Id $PID).SessionId | Select-Object -First 1).Id
    function DwmEngines {
        $counters = @{}
        if ($dwmPid) {
            $items = @(Get-CimInstance Win32_PerfRawData_GPUPerformanceCounters_GPUEngine -Filter "Name LIKE 'pid_${dwmPid}_%'" -ErrorAction SilentlyContinue)
            foreach ($item in $items) {
                if ($item.Name -match "^pid_${dwmPid}_") { $counters[$item.Name] = [int64]$item.RunningTime }
            }
        }
        return $counters
    }
    $before = DwmEngines
    RunCase 'desktop' 'desktop_x86_64.exe' @() @('\[PASS\] DWM composition 12/12') ''
    $after = DwmEngines
    $positive = 0
    foreach ($key in $after.Keys) {
        if ($before.ContainsKey($key)) {
            $delta = $after[$key] - $before[$key]
            if ($delta -gt 0) { ++$positive; Log "DWM_ENGINE $key runningTimeDelta=$delta" }
        }
    }
    Log "DWM_ENGINE_COUNTERS before=$($before.Count) after=$($after.Count) advancing=$positive"
    if ($DisplayWake) { RunCase 'displayWake' 'desktop_x86_64.exe' @('wake') @('\[PASS\] observed display off=1 and on=1','\[PASS\] DWM composition 12/12') '' }
    $passed = @($results | Where-Object result -eq PASS).Count
    Log "SUITE COMPLETE passed=$passed total=$($results.Count) output=$OutputDirectory"
    if ($passed -ne $results.Count) { exit 1 }
} catch { Log "SUITE ERROR $($_.Exception.Message)"; exit 2 }
finally { if ($serial) { $serial.Dispose() } }
