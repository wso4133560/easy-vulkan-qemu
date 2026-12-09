param([Parameter(Mandatory=$true)][string]$WorkDir,
      [Parameter(Mandatory=$true)][string]$IcdManifest,
      [Parameter(Mandatory=$true)][string]$IcdDll)
$ErrorActionPreference = 'Stop'
$version='1.5.10'
New-Item -Force -ItemType Directory -Path $WorkDir | Out-Null
$work=(Resolve-Path $WorkDir).Path
$src="$work\vkQuake2-$version"
$stock="$work\vkquake2-$($version)_win64"

function FetchVerified($url,$output,$expected) {
    if (!(Test-Path $output)) {Invoke-WebRequest $url -UseBasicParsing -OutFile $output}
    if ((Get-FileHash $output -Algorithm SHA256).Hash -ne $expected) {throw "Archive SHA-256 differs: $output"}
}
function Checked($tool,[string[]]$arguments) {
    & $tool @arguments
    if ($LASTEXITCODE -ne 0) {throw "$tool exited with $LASTEXITCODE"}
}
FetchVerified "https://github.com/kondrak/vkQuake2/releases/download/$version/vkquake2-$($version)_win64.zip" "$work\game.zip" '6257b51a933ede248fcd1199a732bc047b6279acf55a2722b7bf66ed38c3d854'
FetchVerified "https://codeload.github.com/kondrak/vkQuake2/tar.gz/refs/tags/$version" "$work\source.tgz" '0d31dab871684f18dbe0d899d68c9f94133292924aa5bac52c39c38c3488fea0'
Expand-Archive "$work\game.zip" $work -Force
Checked tar @('-xzf',"$work\source.tgz",'-C',$work)
Push-Location $src
try {
    Checked git @('apply',"$PSScriptRoot\engine-timing.patch")
    Set-Content 'win32\afxres.h' -Encoding ascii -Value '#include <winres.h>'
    $vswhere=Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $msbuild=(& $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' | Select-Object -First 1)
    if (!$msbuild) {throw 'MSBuild not found'}
    Checked $msbuild @('quake2.vcxproj','/m:4','/p:Configuration=Release','/p:Platform=x64','/v:minimal')
} finally {Pop-Location}
$media="$work\media"
New-Item -ItemType Directory -Force "$media\quake2\baseq2","$media\layer","$media\ring2" | Out-Null
Checked g++ @('-std=c++17','-O2','-shared','-static','-o',"$media\layer\profile.dll","$PSScriptRoot\profile.cpp")
$vsRoot=(& $vswhere -latest -products '*' -requires Microsoft.Component.MSBuild -property installationPath | Select-Object -First 1)
$crt=Get-ChildItem "$vsRoot\VC\Redist\MSVC\*\x64\Microsoft.VC143.CRT" -Directory | Sort-Object FullName -Descending | Select-Object -First 1
foreach ($lib in 'vcruntime140.dll','vcruntime140_1.dll','msvcp140.dll') {
    Copy-Item (Join-Path $crt.FullName $lib) "$media\quake2" -Force
}
Copy-Item "$src\Quake2\quake2.exe","$stock\ref_vk.dll" "$media\quake2" -Force
Copy-Item "$stock\baseq2\pak0.pak","$stock\baseq2\gamex64.dll" "$media\quake2\baseq2" -Force
Copy-Item $IcdManifest "$media\ring2\icd.json" -Force
Copy-Item $IcdDll "$media\ring2\icd.dll" -Force
Copy-Item "$PSScriptRoot\layer.json" "$media\layer" -Force
Copy-Item "$PSScriptRoot\play.cmd","$PSScriptRoot\play.ps1" $media -Force
Get-ChildItem $media -File -Recurse | Get-FileHash -Algorithm SHA256
