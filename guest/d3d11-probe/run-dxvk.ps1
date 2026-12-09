[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$DxvkX64,
    [Parameter(Mandatory=$true)][string]$IcdManifest,
    [string]$Program = (Join-Path $PSScriptRoot 'draw.exe')
)
$ErrorActionPreference = 'Stop'
$stage = Join-Path ([IO.Path]::GetTempPath()) ('EasyD3D11-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $stage | Out-Null
Copy-Item -LiteralPath (Resolve-Path $Program) -Destination "$stage\draw.exe"
foreach ($name in 'd3d11.dll','dxgi.dll') {
    Copy-Item -LiteralPath (Join-Path $DxvkX64 $name) -Destination $stage
}
$start = New-Object Diagnostics.ProcessStartInfo
$start.FileName = "$stage\draw.exe"
$start.WorkingDirectory = $stage
$start.UseShellExecute = $false
$manifest = (Resolve-Path -LiteralPath $IcdManifest).Path
$start.EnvironmentVariables['VK_DRIVER_FILES'] = $manifest
$start.EnvironmentVariables['VK_ICD_FILENAMES'] = $manifest
$start.EnvironmentVariables['DXVK_LOG_PATH'] = $stage
$start.EnvironmentVariables['DXVK_STATE_CACHE'] = '0'
Write-Output "DXVK logs $stage"
$process = [Diagnostics.Process]::Start($start)
try {
    $process.WaitForExit()
    $status = $process.ExitCode
} finally {
    $process.Dispose()
}
exit $status
