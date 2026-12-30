# Create a local self-signed Code Signing certificate for Windows 10 Mobile Test-Signing mode.
# Run once on your Windows build PC; pass the printed Thumbprint to build_all_drivers.py --cert <THUMBPRINT>.
$ErrorActionPreference = 'Stop'

$subject = "CN=MSM8974_W10M_Local_TestCert"
$cert = New-SelfSignedCertificate `
    -Type CodeSigningCert `
    -Subject $subject `
    -KeyUsage DigitalSignature `
    -KeyAlgorithm RSA `
    -KeyLength 2048 `
    -HashAlgorithm SHA256 `
    -CertStoreLocation "Cert:\CurrentUser\My" `
    -NotAfter (Get-Date).AddYears(10)

$outCer = Join-Path $PSScriptRoot "local_test_cert.cer"
Export-Certificate -Cert $cert -FilePath $outCer -Force | Out-Null

Write-Host ""
Write-Host "==============================================================" -ForegroundColor Green
Write-Host "  Local Test-Signing Certificate Created Successfully!" -ForegroundColor Green
Write-Host "==============================================================" -ForegroundColor Green
Write-Host "  Thumbprint : $($cert.Thumbprint)" -ForegroundColor Cyan
Write-Host "  Public CER : $outCer" -ForegroundColor Cyan
Write-Host ""
Write-Host "  Next step: pass --cert $($cert.Thumbprint) to driver-patches\build_all_drivers.py" -ForegroundColor Yellow
Write-Host "  (Keep your private key in your Windows Cert Store; NEVER commit .pfx files to Git!)" -ForegroundColor Gray
