# Read the running kernel's state, including when a BCD change is pending reboot.
function Test-GuestTestSigning {
    if (-not ('Workbench.CodeIntegrity' -as [type])) {
        Add-Type -Namespace Workbench -Name CodeIntegrity -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("ntdll.dll")]
private static extern int NtQuerySystemInformation(int infoClass,
    [System.Runtime.InteropServices.In, System.Runtime.InteropServices.Out] uint[] data,
    uint length, System.IntPtr returnedLength);
public static bool TestSigningEnabled() {
    uint[] info = { 8, 0 };
    int status = NtQuerySystemInformation(103, info, 8, System.IntPtr.Zero);
    if (status < 0) throw new System.InvalidOperationException("Code integrity query failed: " + status);
    return (info[1] & 0x02) != 0;
}
'@
    }
    return [Workbench.CodeIntegrity]::TestSigningEnabled()
}

# Called only after Driver.ps1 has verified the VM, release hash and operator consent.
function Install-StagedPackage($release, $archive) {
    if (-not (Test-GuestTestSigning)) {
        & bcdedit.exe /set '{current}' testsigning on | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Could not enable test signing in this guest.' }
        Write-Host 'Restart with the installation display still selected, log in, and run Stage.cmd again.'
        return 3010
    }

    $parent = [Environment]::GetFolderPath('ProgramFiles')
    $stage = Join-Path $parent ('vgpu3d-stage-' + [guid]::NewGuid().ToString('N'))
    New-Item -Path $stage -ItemType Directory -ErrorAction Stop | Out-Null
    try {
        Expand-Archive -LiteralPath $archive -DestinationPath $stage
        $package = Join-Path $stage 'vgpu3d'
        $cert = Get-ChildItem Cert:\LocalMachine\My | Where-Object {
            $_.Subject -eq 'CN=vgpu test signing' -and $_.HasPrivateKey -and
            $_.NotAfter -gt (Get-Date).AddDays(30) -and $_.NotBefore -lt (Get-Date)
        } | Select-Object -First 1
        if (-not $cert) {
            $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject 'CN=vgpu test signing' -CertStoreLocation Cert:\LocalMachine\My -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 -NotAfter (Get-Date).AddYears(5)
        }
        $cer = Join-Path $stage 'vgpu-test.cer'
        Export-Certificate -Cert $cert -FilePath $cer | Out-Null
        foreach ($store in 'Root','TrustedPublisher') {
            & certutil.exe -f -addstore $store $cer | Out-Host
            if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath "Cert:\LocalMachine\$store\$($cert.Thumbprint)")) {
                throw "Could not trust the local signing certificate in $store."
            }
        }
        $sys = Join-Path $package 'viogpu3d.sys'
        $signature = Set-AuthenticodeSignature -FilePath $sys -Certificate $cert -HashAlgorithm SHA256
        if ($signature.Status -ne 'Valid') { throw "Driver signature verification failed: $($signature.StatusMessage)" }
        & (Join-Path $package 'tools\Inf2Cat.exe') "/driver:$package" /os:10_X64 /uselocaltime | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Inf2Cat could not create the driver catalog (exit $LASTEXITCODE)." }
        $signature = Set-AuthenticodeSignature -FilePath (Join-Path $package 'vgpu3d.cat') -Certificate $cert -HashAlgorithm SHA256
        if ($signature.Status -ne 'Valid') { throw "Catalog signature verification failed: $($signature.StatusMessage)" }
        $inf = Join-Path $package 'vgpu3d.inf'
        & pnputil.exe /add-driver $inf | Out-Host
        if ($LASTEXITCODE -ne 0) { throw "Could not stage vgpu3d.inf (exit $LASTEXITCODE)." }
        $registered = @(Get-WindowsDriver -Online | Where-Object {
            (Split-Path $_.OriginalFileName -Leaf) -eq 'vgpu3d.inf' -and [string]$_.Version -eq $release.version
        })
        if (-not $registered.Count) { throw 'The pinned vgpu3d package was not found in DriverStore.' }
        Write-Host "DriverStore contains vgpu3d $($release.version). Fully shut down Windows, switch off the installation display, boot with Venus, then run Install.cmd."
        return 0
    } finally {
        $actual = (Resolve-Path -LiteralPath $stage).Path
        if ([IO.Path]::GetDirectoryName($actual) -eq $parent -and [IO.Path]::GetFileName($actual) -match '^vgpu3d-stage-[0-9a-f]{32}$') {
            Remove-Item -LiteralPath $actual -Recurse -Force
        }
    }
}
