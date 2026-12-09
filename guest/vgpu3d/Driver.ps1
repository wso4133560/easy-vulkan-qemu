[CmdletBinding()]
param([switch]$Install, [switch]$Stage, [switch]$AcceptTestSigning, [switch]$DisableLegacyRemoting)

$ErrorActionPreference = 'Stop'
$release = Get-Content -LiteralPath (Join-Path $PSScriptRoot 'release.json') -Raw | ConvertFrom-Json
$os = Get-CimInstance Win32_OperatingSystem
if (-not [Environment]::Is64BitOperatingSystem -or [int]$os.BuildNumber -lt 22000 -or $os.ProductType -ne 1) {
    throw 'Use this media inside the Windows 11 x64 QEMU guest.'
}
$cpu = Get-CimInstance Win32_Processor | Select-Object -First 1
if ($cpu.Architecture -ne 9) { throw 'The driver requires an x64 guest.' }

$adapters = @(Get-CimInstance Win32_PnPEntity | Where-Object {
    $_.Present -and $_.PNPDeviceID -like 'PCI\VEN_1AF4&DEV_1050*'
})
if ($Stage -and $Install) { throw 'Select either -Stage or -Install.' }
if ($Stage) {
    $standard = @(Get-CimInstance Win32_PnPEntity | Where-Object { $_.Present -and $_.PNPDeviceID -like 'PCI\VEN_1234&DEV_1111*' })
    if (-not $standard.Count -or $adapters.Count) { throw 'Stage the package inside the dedicated test VM with the standard VGA installation display selected.' }
} elseif ($adapters.Count -eq 0) { throw 'VirtIO GPU 1AF4:1050 is missing. Select Venus, or run Stage.cmd on the installation display.' }
if (-not ($Install -or $Stage) -and ($AcceptTestSigning -or $DisableLegacyRemoting)) { throw 'These switches require -Install or -Stage.' }
foreach ($name in 'VK_DRIVER_FILES','VK_ICD_FILENAMES','VK_LOADER_DRIVERS_SELECT','VK_LOADER_DRIVERS_DISABLE') {
    $override = [Environment]::GetEnvironmentVariable($name)
    if ($override) { throw "$name=$override overrides default Vulkan device discovery. Start a clean guest session and retry." }
}

if ($Install -or $Stage) {
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
    if (-not $admin) {
        if ($AcceptTestSigning -or $DisableLegacyRemoting) { throw 'Use an elevated 64-bit PowerShell for automated install.' }
        $mode = if ($Stage) { '-Stage' } else { '-Install' }
        $installArgs = '-NoProfile -ExecutionPolicy RemoteSigned -File "' + $PSCommandPath + '" ' + $mode
        $child = Start-Process powershell.exe -Verb RunAs -ArgumentList $installArgs -PassThru -Wait
        exit $child.ExitCode
    }
    if (-not [Environment]::Is64BitProcess) { throw 'Open 64-bit PowerShell for this installer.' }
    $secureBoot = $null
    try { $secureBoot = Confirm-SecureBootUEFI } catch { Write-Verbose $_.Exception.Message }
    if ($secureBoot) { throw 'Secure Boot is enforced in this guest. Use a dedicated test VM with unenforced Secure Boot.' }
    $installer = Join-Path $PSScriptRoot $release.installer
    if ((Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash -ne $release.sha256) {
        throw 'Installer SHA-256 mismatch. Recreate the driver media.'
    }
    if ($Stage) {
        $archive = Join-Path $PSScriptRoot $release.package.installer
        if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $release.package.sha256) {
            throw 'Driver package SHA-256 mismatch. Recreate the driver media.'
        }
        Write-Host 'Staging prepares the signed driver in Windows DriverStore before the first Venus boot.'
    }
    $loaders = @("$env:windir\System32\vulkan-1.dll", "$env:windir\SysWOW64\vulkan-1.dll")
    $missingLoaders = @($loaders | Where-Object { -not (Test-Path -LiteralPath $_) })
    if ($missingLoaders.Count) {
        $runtime = Join-Path $PSScriptRoot $release.runtime.installer
        if ((Get-FileHash -LiteralPath $runtime -Algorithm SHA256).Hash -ne $release.runtime.sha256) {
            throw 'Vulkan runtime SHA-256 mismatch. Recreate the driver media.'
        }
        Write-Host "The LunarG Vulkan Runtime installer will provide the missing loaders: $missingLoaders"
    }
    Write-Host "vgpu3d $($release.version). The upstream wizard requires administrator approval."
    Write-Host 'It may enable guest test signing, trust a local signing certificate, restart the display and request a reboot.'
    Write-Host 'Use a dedicated test VM with Secure Boot unenforced. Save open work first.'
    $remotingManifest = Join-Path $env:ProgramFiles 'Easy Vulkan Remote\remoting.json'
    $activeKeys = @(foreach ($key in 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers','HKLM:\SOFTWARE\WOW6432Node\Khronos\Vulkan\Drivers') {
        $value = Get-Item -LiteralPath $key -ErrorAction SilentlyContinue
        if ($value -and $value.GetValue($remotingManifest, -1) -eq 0) { $key }
    })
    if ($activeKeys.Count) {
        Write-Host "This VM also registers Easy Vulkan Remote ($remotingManifest)."
        Write-Host 'Switching this VM to Venus disables only that legacy ICD registration. Other Vulkan drivers stay as configured.'
        if ($AcceptTestSigning -and -not $DisableLegacyRemoting) {
            throw 'To switch this test VM to Venus, also specify -DisableLegacyRemoting.'
        }
    }
    if (-not $AcceptTestSigning -and (Read-Host 'Type INSTALL to apply these changes') -cne 'INSTALL') {
        Write-Host 'Cancelled.'
        exit 0
    }
    if ($missingLoaders.Count) {
        $runtimeOptions = @{ FilePath = $runtime; PassThru = $true; Wait = $true }
        if ($AcceptTestSigning) { $runtimeOptions.ArgumentList = '/S' }
        $installedRuntime = Start-Process @runtimeOptions
        if ($installedRuntime.ExitCode -ne 0 -or @($loaders | Where-Object { -not (Test-Path -LiteralPath $_) }).Count) {
            throw "Vulkan runtime installation did not provide both loaders (exit $($installedRuntime.ExitCode))."
        }
    }
    $changedKeys = @()
    try {
        if ($Stage) {
            . (Join-Path $PSScriptRoot 'Stage-Package.ps1')
            $stageCode = Install-StagedPackage $release $archive
            if ($stageCode -ne 0) { exit $stageCode }
        }
        foreach ($key in $activeKeys) {
            Set-ItemProperty -LiteralPath $key -Name $remotingManifest -Value 1 -Type DWord
            $changedKeys += $key
            Write-Host "Changed $key : $remotingManifest from 0 to 1. Set it back to 0 when switching back."
        }
        if ($Stage) { exit 0 }
        $options = @{ FilePath = $installer; PassThru = $true; Wait = $true }
        if ($AcceptTestSigning) { $options.ArgumentList = '/S' }
        $setup = Start-Process @options
        if ($setup.ExitCode -notin 0,3010) { throw "Setup exited with code $($setup.ExitCode)." }
    } catch {
        foreach ($key in $changedKeys) {
            Set-ItemProperty -LiteralPath $key -Name $remotingManifest -Value 0 -Type DWord
            Write-Host "Restored $key : $remotingManifest to 0."
        }
        throw
    }
    $runOnceKey = Get-Item -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\RunOnce' -ErrorAction SilentlyContinue
    $runOnce = if ($runOnceKey) { $runOnceKey.GetValue('vgpu3d-setup', $null) }
    $needsRestart = @(Get-CimInstance Win32_PnPEntity | Where-Object {
        $_.Present -and $_.PNPDeviceID -like 'PCI\VEN_1AF4&DEV_1050*' -and $_.ConfigManagerErrorCode -eq 14
    })
    if ($setup.ExitCode -eq 3010 -or $runOnce -or $needsRestart.Count) {
        Write-Host 'Reboot the guest and log in to complete driver installation.'
        exit 3010
    }
    $adapters = @(Get-CimInstance Win32_PnPEntity | Where-Object {
        $_.Present -and $_.PNPDeviceID -like 'PCI\VEN_1AF4&DEV_1050*'
    })
}

$drivers = @(Get-CimInstance Win32_PnPSignedDriver)
$verified = $false
foreach ($adapter in $adapters) {
    $driver = $drivers | Where-Object { $_.DeviceID -eq $adapter.PNPDeviceID } | Select-Object -First 1
    Write-Host "$($adapter.Name) | $($adapter.PNPDeviceID) | status $($adapter.ConfigManagerErrorCode) | driver $($driver.DriverVersion)"
    if ($adapter.ConfigManagerErrorCode -eq 0 -and $adapter.Name -like '*vgpu*WDDM*' -and $driver.DriverVersion -eq $release.version) {
        $verified = $true
    }
}
if (-not $verified) { throw 'The pinned WDDM driver is not active. Check the installer log, Device Manager and reboot state.' }
$info = Get-Command vulkaninfo.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
if ($info) {
    $summary = & $info.Source --summary
    if ($LASTEXITCODE -ne 0) { throw "vulkaninfo failed ($LASTEXITCODE)." }
    $names = @($summary | Select-String 'deviceName\s*=\s*Virtio-GPU Venus \(.+\)')
    if ($names.Count -eq 0) { throw 'The Vulkan loader did not enumerate a Virtio-GPU Venus device.' }
    $names | ForEach-Object { Write-Host $_.Line.Trim() }
} else {
    Write-Host 'WDDM check passed. Vulkan device enumeration requires vulkaninfo.exe on PATH.'
}
