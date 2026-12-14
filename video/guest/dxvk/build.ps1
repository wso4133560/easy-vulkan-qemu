# Run from an MSYS2 UCRT64 toolchain environment on Windows x64.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Dxvk,
    [Parameter(Mandatory)][string]$Vgpu3d,
    [Parameter(Mandatory)][string]$Output,
    [ValidateCount(2,2)][string[]]$VideoProfile,
    [ValidateRange(1,64)][int]$Jobs = 4
)
$ErrorActionPreference = 'Stop'

function Invoke-VideoBuildTool {
    param([string]$Program, [string[]]$Arguments)
    & $Program @Arguments
    if ($LASTEXITCODE) { throw "$Program exited with $LASTEXITCODE" }
}

foreach ($tool in @('python.exe','git.exe','g++.exe','meson.exe','ninja.exe','strip.exe','glslangValidator.exe')) {
    Get-Command $tool -CommandType Application -ErrorAction Stop | Out-Null
}
if (Test-Path -LiteralPath $Output) { throw 'Use a new build directory' }
$source = (Resolve-Path -LiteralPath $Dxvk).Path
$vgpu = (Resolve-Path -LiteralPath $Vgpu3d).Path
$root = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$tree = Join-Path $root 'source'
$build = Join-Path $root 'build'
$test = Join-Path $root 'gate.exe'
$prepareArgs = @('-B', "$PSScriptRoot\prepare.py", $source, $vgpu, $tree)
if ($VideoProfile) {
    $prepareArgs += @('--video-profile', (Resolve-Path -LiteralPath $VideoProfile[0]).Path,
        (Resolve-Path -LiteralPath $VideoProfile[1]).Path)
}
Invoke-VideoBuildTool 'python.exe' $prepareArgs
Invoke-VideoBuildTool 'g++.exe' @('-std=c++20','-Wall','-Werror','-I', "$tree\include\vulkan\include",
    '-I', "$tree\src\dxvk", "$PSScriptRoot\gate.cpp", '-o', $test)
Invoke-VideoBuildTool $test @()
Invoke-VideoBuildTool 'meson.exe' @('setup', $build, $tree, '-Dbuild_id=false', '-Denable_d3d9=false',
    '-Denable_d3d8=false', '-Denable_d3d10=false', '--buildtype=release', '-Dcpp_std=c++20')
Invoke-VideoBuildTool 'ninja.exe' @('-C', $build, '-j', "$Jobs",
    'src/d3d11/dxvk_d3d11.dll', 'src/dxgi/dxvk_dxgi.dll')
foreach ($part in @('d3d11', 'dxgi')) {
    $dll = "dxvk_$part.dll"
    Invoke-VideoBuildTool 'strip.exe' @('-o', "$root\$dll", "$build\src\$part\$dll")
    Get-FileHash -Algorithm SHA256 -LiteralPath "$root\$dll"
}
