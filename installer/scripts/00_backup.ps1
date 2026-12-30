# Step 00: Mandatory Hardware Check & Stock Android / EFS Backup
. (Join-Path $PSScriptRoot "common.ps1")

Write-Banner "STEP 0: HARDWARE CHECK & MANDATORY BACKUP (GPT + EFS + BOOT)"
$dev = Wait-TwrpDevice
Push-TwrpHelpers $dev.Serial

$bDir = Join-Path $Script:BackupsDir "$($dev.Serial)_android_stock"
New-Item -ItemType Directory -Force -Path $bDir | Out-Null

Write-Step "1/3. Reading and backing up current Primary + Backup GPT..."
$curPri = Join-Path $bDir "gpt_current_pri.bin"
$curBak = Join-Path $bDir "gpt_current_bak.bin"
$gpt = Read-DeviceGpt -Serial $dev.Serial -TotalSectors $dev.TotalSectors -OutPri $curPri -OutBak $curBak

$p27 = $gpt.Parts | Where-Object { $_.Index -eq 27 }
$isAndroid = ($p27 -and $p27.Name -eq "system")
if ($isAndroid) {
    Copy-Item -Force $curPri (Join-Path $bDir "gpt_stock_pri.bin")
    Copy-Item -Force $curBak (Join-Path $bDir "gpt_stock_bak.bin")
    Write-Ok "Stock Android GPT detected and saved -> gpt_stock_pri.bin & gpt_stock_bak.bin"
} else {
    Write-Warn "Device is already partitioned for $($p27.Name)."
    if (-not (Test-Path (Join-Path $bDir "gpt_stock_pri.bin"))) {
        $pair = Build-AndroidStockGptPair ([System.IO.File]::ReadAllBytes($curPri)) $dev.TotalSectors
        [System.IO.File]::WriteAllBytes((Join-Path $bDir "gpt_stock_pri.bin"), $pair.Primary)
        [System.IO.File]::WriteAllBytes((Join-Path $bDir "gpt_stock_bak.bin"), $pair.Backup)
        Write-Ok "Synthesized clean Stock Android GPT matching this device's p1..p26."
    }
}

Write-Step "2/3. Backing up critical partitions (boot, recovery, persist, EFS/NV p10..p13, p17, p18)..."
$critParts = @(
    @{ Name="boot";        Dev="/dev/block/mmcblk0p7" },
    @{ Name="recovery";    Dev="/dev/block/mmcblk0p16" },
    @{ Name="modemst1";    Dev="/dev/block/mmcblk0p10" },
    @{ Name="modemst2";    Dev="/dev/block/mmcblk0p11" },
    @{ Name="oppodycnvbk"; Dev="/dev/block/mmcblk0p12" },
    @{ Name="oppostanvbk"; Dev="/dev/block/mmcblk0p13" },
    @{ Name="persist";     Dev="/dev/block/mmcblk0p14" },
    @{ Name="fsg";         Dev="/dev/block/mmcblk0p17" },
    @{ Name="fsc";         Dev="/dev/block/mmcblk0p18" }
)

$sums = @()
foreach ($cp in $critParts) {
    $dst = Join-Path $bDir "$($cp.Name).img"
    if ($cp.Name -eq "boot" -and -not $isAndroid -and (Test-Path $dst)) {
        Write-Warn "Preserving previously backed up Android boot.img (not overwriting with UEFI boot)."
    } else {
        Write-Host ("  Pulling {0,-12} ({1})..." -f $cp.Name, $cp.Dev) -NoNewline
        Invoke-Adb -Serial $dev.Serial -ArgsList @("pull", $cp.Dev, $dst) | Out-Null
        $sz = (Get-Item $dst).Length
        $sums += "$(Get-FileSha256Lower $dst)  $($cp.Name).img"
        Write-Host (" OK ({0:N2} MiB)" -f ($sz/1MB)) -ForegroundColor Green
    }
}

if ($isAndroid) {
    Write-Host ""
    Write-Host "  [Optional] Also back up Android 'system' (2 GiB) for full 1-click snapshot restore later?" -ForegroundColor Cyan
    $ans = Read-Host "  Enter Y to back up system.img, or press Enter to skip (default N)"
    if ($ans -match '^[Yy]') {
        Write-Host "  Pulling system.img (2048 MiB, takes ~3-6 minutes)..." -ForegroundColor Yellow
        $sysDst = Join-Path $bDir "system_android.img"
        Invoke-Adb -Serial $dev.Serial -ArgsList @("pull", "/dev/block/mmcblk0p27", $sysDst) | Out-Null
        $sums += "$(Get-FileSha256Lower $sysDst)  system_android.img"
        Write-Ok "Saved system_android.img!"
    }
}

Write-Step "3/3. Writing backup metadata & SHA256SUMS.txt..."
[PSCustomObject]@{
    Serial       = $dev.Serial
    TotalSectors = $dev.TotalSectors
    Timestamp    = (Get-Date -Format "yyyy-MM-dd HH:mm:ss")
    WasAndroid   = $isAndroid
} | ConvertTo-Json | Set-Content -Path (Join-Path $bDir "backup_info.json") -Encoding UTF8

$sums += "$(Get-FileSha256Lower (Join-Path $bDir 'gpt_stock_pri.bin'))  gpt_stock_pri.bin"
$sums += "$(Get-FileSha256Lower (Join-Path $bDir 'gpt_stock_bak.bin'))  gpt_stock_bak.bin"
$sums | Set-Content -Path (Join-Path $bDir "SHA256SUMS.txt") -Encoding ASCII

Write-Banner "MANDATORY BACKUP COMPLETE!"
Write-Host "  Backup folder: $bDir" -ForegroundColor Green
Write-Host "  Keep this folder safe! You may now run 01_INSTALL_WP10.bat." -ForegroundColor Cyan
