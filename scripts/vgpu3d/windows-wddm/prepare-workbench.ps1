param(
    [Parameter(Mandatory)][string]$RendererBuild,
    [string]$QtBuild = 'temp/check-build',
    [string]$Firmware = 'D:/code/qemu/pc-bios',
    [string]$MsysRoot = 'C:/msys64'
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
Push-Location $root
try {
    $runtime = 'out/QEMU-Workbench/runtime'
    $bundle = 'out/QEMU-Workbench-Venus'
    $machine = 'vm/windows-venus-test'
    $library = "$machine/workbench-venus.json"
    $base = (Resolve-Path "$machine/wddm-standalone.qcow2").Path
    $firmwarePath = (Resolve-Path $Firmware).Path
    $msys = (Resolve-Path $MsysRoot).Path
    $tools = @("$runtime/qemu-img.exe", "$runtime/qemu-system-x86_64.exe",
               "$runtime/rutabaga_gfx_ffi.dll", "$runtime/gfxstream_backend.dll",
               "$runtime/EVQTOOLS.iso", "$RendererBuild/evq-wddm-lab.exe",
               "$RendererBuild/evq-media.dll", "$RendererBuild/tools.iso")
    $launcher = "$QtBuild/qemu-vulkan-launcher.exe"
    foreach ($path in $tools + @($launcher, "$RendererBuild/evq-amf.exe", "$msys/ucrt64/bin/Qt6Core.dll")) {
        if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path" }
    }
    New-Item -ItemType Directory -Path "$bundle/runtime" -Force | Out-Null
    Copy-Item -LiteralPath $tools -Destination "$bundle/runtime" -Force
    Copy-Item -LiteralPath $launcher -Destination $bundle -Force
    Copy-Item -LiteralPath "$RendererBuild/evq-amf.exe" -Destination $bundle -Force
    if (Test-Path -LiteralPath "$QtBuild/qemu-vm-console-tests.exe") {
        Copy-Item -LiteralPath "$RendererBuild/evq-amf.exe" -Destination $QtBuild -Force
    }
    if (!(Test-Path -LiteralPath $library)) {
        $profile = [ordered]@{
            id = [guid]::NewGuid().ToString()
            name = 'Windows 11 - VirtIO GPU / Venus (Lab)'
            qemuDirectory = (Resolve-Path "$bundle/runtime").Path
            firmwareDirectory = $firmwarePath
            baseImage = $base
            diskImage = 'workbench-venus.qcow2'
            seedImage = (Resolve-Path "$bundle/runtime/tools.iso").Path
            cpuCount = 4
            memoryMiB = 4096
            diskGiB = 80
            accelerator = 'whpx'
            diskBus = 'ide'
            windowsVenus = $true
            windowsGpuConsole = $true
            networkEnabled = $false
            extraArguments = @('-serial','null')
        }
        $json = @{schemaVersion = 1; profiles = @($profile)} | ConvertTo-Json -Depth 5
        [IO.File]::WriteAllText((Join-Path $root $library), $json, [Text.UTF8Encoding]::new($false))
    }
    @"
@echo off
setlocal
set "PATH=%~dp0runtime;$msys\ucrt64\bin;$msys\usr\bin;%PATH%"
set "EASY_VULKAN_QEMU_PROFILE_STORE=%~dp0..\..\vm\windows-venus-test\workbench-venus.json"
start "" "%~dp0qemu-vulkan-launcher.exe"
"@ | Set-Content -Encoding ASCII -LiteralPath "$bundle/Start-Venus.cmd"
    (Resolve-Path "$bundle/Start-Venus.cmd").Path
} finally {
    Pop-Location
}
