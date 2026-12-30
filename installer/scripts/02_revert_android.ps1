# Step 02: 1-Click Revert OnePlus X back to Stock Android GPT + Boot
. (Join-Path $PSScriptRoot "common.ps1")

Write-Banner "STEP 2: 1-CLICK REVERT TO ANDROID (ONEPLUS X)"
$dev = Wait-TwrpDevice
Push-TwrpHelpers $dev.Serial

$bDir = Join-Path $Script:BackupsDir "$($dev.Serial)_android_stock"
$tmpWork = Join-Path ([System.IO.Path]::GetTempPath()) "opx_revert_$($dev.Serial)"
New-Item -ItemType Directory -Force -Path $tmpWork | Out-Null

Write-Step "1/4. Preparing Stock Android GPT (preserving p1..p26 100%)..."
$oldPri = Join-Path $tmpWork "cur_pri.bin"; $oldBak = Join-Path $tmpWork "cur_bak.bin"
$null = Read-DeviceGpt -Serial $dev.Serial -TotalSectors $dev.TotalSectors -OutPri $oldPri -OutBak $oldBak

$stkPri = Join-Path $bDir "gpt_stock_pri.bin"; $stkBak = Join-Path $bDir "gpt_stock_bak.bin"
$newPri = Join-Path $tmpWork "android_pri.bin"; $newBak = Join-Path $tmpWork "android_bak.bin"

if ((Test-Path $stkPri) -and (Test-Path $stkBak)) {
    $sInfo = Parse-GptPrimary ([System.IO.File]::ReadAllBytes($stkPri))
    if ($sInfo.AltLba -eq ($dev.TotalSectors - [int64]1)) {
        Copy-Item -Force $stkPri $newPri; Copy-Item -Force $stkBak $newBak
        Write-Ok "Using exact backed-up Stock Android GPT for this device."
    } else {
        $pair = Build-AndroidStockGptPair ([System.IO.File]::ReadAllBytes($oldPri)) $dev.TotalSectors
        [System.IO.File]::WriteAllBytes($newPri, $pair.Primary); [System.IO.File]::WriteAllBytes($newBak, $pair.Backup)
        Write-Warn "Backup GPT sector mismatch -> synthesized Stock Android GPT from current p1..p26."
    }
} else {
    $pair = Build-AndroidStockGptPair ([System.IO.File]::ReadAllBytes($oldPri)) $dev.TotalSectors
    [System.IO.File]::WriteAllBytes($newPri, $pair.Primary); [System.IO.File]::WriteAllBytes($newBak, $pair.Backup)
    Write-Warn "No backup folder found -> synthesized Stock Android GPT from current p1..p26."
}

$hasBootBak = Test-Path (Join-Path $bDir "boot.img")
$hasSysBak  = Test-Path (Join-Path $bDir "system_android.img")

Write-Host ""
Write-Host "  Choose revert mode:" -ForegroundColor Cyan
Write-Host "    [1] Clean Android revert: restore GPT + format ext4 (system/userdata/cache) + restore boot.img" -ForegroundColor White
Write-Host "        (Ready to flash any OxygenOS / LineageOS .zip in TWRP)" -ForegroundColor Gray
if ($hasSysBak) {
    Write-Host "    [2] Full snapshot restore: restore GPT + boot.img + backed-up system_android.img" -ForegroundColor Green
}
$promptStr = if ($hasSysBak) { "  Select 1 or 2" } else { "  Select 1" }
$mode = Read-Host $promptStr
if ($mode -ne "1" -and -not ($mode -eq "2" -and $hasSysBak)) { Write-Fail "Invalid selection or cancelled." }

Write-Host "`n  WARNING: This will WIPE Windows 10 Mobile (p27..p31) and restore Android partitions!" -ForegroundColor Yellow
if ((Read-Host "  Type 'REVERT' exactly to confirm") -ne "REVERT") { Write-Fail "Cancelled by user." }

Write-Step "2/4. Restoring Stock Android GPT (p27 system, p28 userdata, p29 grow)..."
Write-GptAtomicAndReload -Serial $dev.Serial -TotalSectors $dev.TotalSectors `
    -OldPriPath $oldPri -OldBakPath $oldBak -NewPriPath $newPri -NewBakPath $newBak `
    -ExpectedPartNums @(27, 28, 29)

Write-Step "3/4. Formatting Android partitions (ext4)..."
Invoke-AdbShell -Serial $dev.Serial -Cmd 'for m in /system /data /cache; do umount $m 2>/dev/null; done; true' | Out-Null

if ($mode -eq "2") {
    Write-Host "  Restoring system_android.img (2048 MiB) to p27..." -ForegroundColor Yellow
    $fs = [System.IO.File]::OpenRead((Join-Path $bDir "system_android.img"))
    try {
        $chunkSz = 128 * 1024 * 1024; $buf = New-Object byte[] $chunkSz; $tmpCh = Join-Path $tmpWork "sys_chunk.bin"; $offMb = 0
        while (($n = $fs.Read($buf, 0, $chunkSz)) -gt 0) {
            if ($n -eq $chunkSz) { [System.IO.File]::WriteAllBytes($tmpCh, $buf) }
            else { $s = New-Object byte[] $n; [Array]::Copy($buf, 0, $s, 0, $n); [System.IO.File]::WriteAllBytes($tmpCh, $s) }
            Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $tmpCh, "/tmp/sc.bin") | Out-Null
            Invoke-AdbShell -Serial $dev.Serial -Cmd "dd if=/tmp/sc.bin of=/dev/block/mmcblk0p27 bs=1048576 seek=$offMb conv=notrunc 2>/dev/null && rm -f /tmp/sc.bin" | Out-Null
            $offMb += [int]($n / 1048576)
            Write-Host ("    Written {0} / 2048 MiB..." -f $offMb)
        }
    } finally { $fs.Close() }
    Write-Ok "Restored system_android.img!"
} else {
    Invoke-AdbShell -Serial $dev.Serial -Cmd '/sbin/mke2fs -t ext4 -F /dev/block/mmcblk0p27' | Out-Null
    Write-Ok "Formatted system (p27) as ext4."
}

Invoke-AdbShell -Serial $dev.Serial -Cmd '/sbin/mke2fs -t ext4 -F /dev/block/mmcblk0p28 && /sbin/mke2fs -t ext4 -F /dev/block/mmcblk0p15 && sync' | Out-Null
Write-Ok "Formatted userdata (p28) and cache (p15) as ext4."

Write-Step "4/4. Restoring Android boot (p7)..."
if ($hasBootBak) {
    Invoke-Adb -Serial $dev.Serial -ArgsList @("push", (Join-Path $bDir "boot.img"), "/tmp/boot_android.img") | Out-Null
    Invoke-AdbShell -Serial $dev.Serial -Cmd "dd if=/tmp/boot_android.img of=/dev/block/mmcblk0p7 bs=1048576 2>/dev/null && rm -f /tmp/boot_android.img && sync" | Out-Null
    Write-Ok "Restored backed-up Android boot.img to p7!"
} else {
    Write-Warn "No Android boot.img in backup -> stay in TWRP and flash any OxygenOS/LineageOS .zip (which flashes boot.img)."
}

Write-Banner "REVERT TO ANDROID COMPLETE!"
Write-Host "  Your OnePlus X is back on the Stock Android partition layout (system 2GB / userdata 12GB / cache 512MB)." -ForegroundColor Green
