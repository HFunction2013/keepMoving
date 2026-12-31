# Sign the kmbugcheck.sys with an HFunction2013 self-signed code-signing cert.
#
# The certificate is generated inside the CI runner (private key never leaves
# the runner or is committed).  The matching public .cer is exported alongside
# the signed .sys so the testsigning package can ship the trust anchor.
#
# Usage:
#   pwsh scripts/sign-driver.ps1 -Sys build\kmbugcheck.sys -CertOut dist\HFunction2013-driver-cert.cer

param(
    [Parameter(Mandatory = $true)][string]$Sys,
    [Parameter(Mandatory = $true)][string]$CertOut,
    [string]$Subject = "CN=HFunction2013"
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $Sys)) { throw "driver not found: $Sys" }

$cert = Get-ChildItem Cert:\CurrentUser\My |
    Where-Object { $_.Subject -eq $Subject -and $_.HasPrivateKey } |
    Select-Object -First 1

if (-not $cert) {
    Write-Host "generating self-signed code-signing cert: $Subject"
    $cert = New-SelfSignedCertificate `
        -Type CodeSigningCert `
        -Subject $Subject `
        -CertStoreLocation Cert:\CurrentUser\My `
        -KeyExportPolicy NonExportable `
        -HashAlgorithm SHA256
} else {
    Write-Host "reusing existing code-signing cert: $Subject"
}

Write-Host "cert thumbprint: $($cert.Thumbprint)"

$certDir = Split-Path -Parent $CertOut
if (-not (Test-Path $certDir)) { New-Item -ItemType Directory -Force $certDir | Out-Null }
Export-Certificate -Cert $cert -FilePath $CertOut -Force | Out-Null
Write-Host "public cert exported: $CertOut"

# Locate signtool shipped with the Windows Kits.
$kitsRoot = "C:\Program Files (x86)\Windows Kits\10"
$signtool = Get-ChildItem "$kitsRoot\bin" -Directory |
    Where-Object { $_.Name -match '^10\.0\.\d+\.0$' } |
    Sort-Object Name -Descending |
    ForEach-Object { Join-Path $_.FullName "x64\signtool.exe" } |
    Where-Object { Test-Path $_ } |
    Select-Object -First 1

if (-not $signtool) { throw "signtool.exe not found under $kitsRoot" }
Write-Host "signtool: $signtool"

& $signtool sign /fd SHA256 /sha1 $cert.Thumbprint $Sys
if ($LASTEXITCODE -ne 0) { throw "signtool sign failed with $LASTEXITCODE" }

Write-Host "driver signed: $Sys"
