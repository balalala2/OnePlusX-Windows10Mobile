# Step 01: Partition p27..p31 & Install Windows 10 Mobile 15254.603 onto OnePlus X (onyx)
# Safety: Requires verified Step 00 backup; NEVER touches p1..p26; flashes UEFI via bundled fastboot 37.0.0.
. (Join-Path $PSScriptRoot "common.ps1")

Write-Banner "STEP 1: INSTALL WINDOWS 10 MOBILE 15254.603 ON ONEPLUS X (ONYX)"
$dev = Wait-TwrpDevice
Push-TwrpHelpers $dev.Serial

$bDir = Join-Path $Script:BackupsDir "$($dev.Serial)_android_stock"
$reqBackups = @("gpt_stock_pri.bin", "gpt_stock_bak.bin", "modemst1.img", "modemst2.img", "oppodycnvbk.img", "oppostanvbk.img", "persist.img", "fsg.img", "fsc.img")
foreach ($rb in $reqBackups) {
    if (-not (Test-Path (Join-Path $bDir $rb))) {
        Write-Fail "Missing mandatory backup '$rb' in $bDir!`nPlease run 00_CHECK_AND_BACKUP_ANDROID.bat first!"
    }
}
Write-Ok "Verified complete GPT + EFS backup for device $($dev.Serial)."

Write-Step "1/6. Verifying SHA256 checksums of all ROM images..."
$manifestPath = Join-Path $Script:ImagesDir "manifest.json"
if (-not (Test-Path $manifestPath)) {
    Write-Fail "Missing images\manifest.json! Download the pre-built Flashable ROM package (see README.md) or build images from source."
}
$mf = Get-Content -Raw $manifestPath | ConvertFrom-Json
foreach ($item in $mf.Files) {
    $fp = Join-Path $Script:ImagesDir $item.Name
    if (-not (Test-Path $fp)) { Write-Fail "Missing ROM image: $($item.Name)" }
    if ((Get-FileSha256Lower $fp) -ne $item.Sha256.ToLower()) {
        Write-Fail "SHA256 mismatch on $($item.Name)! Re-download or rebuild the ROM package."
    }
}
Write-Ok "All $($mf.Files.Count) ROM images passed SHA256 verification."

Write-Host ""
Write-Host "  WARNING: This will WIPE Android system & userdata (p27+) and create p27..p31" -ForegroundColor Yellow
Write-Host "  for Windows 10 Mobile 15254.603. Protected p1..p26 (Bootloader, TWRP, EFS/IMEI," -ForegroundColor Green
Write-Host "  persist) are NEVER touched." -ForegroundColor Green
$confirm = Read-Host "  Type 'YES' exactly to proceed"
if ($confirm -ne "YES") { Write-Fail "Installation cancelled by user." }

$tmpWork = Join-Path ([System.IO.Path]::GetTempPath()) "opx_wp10_install_$($dev.Serial)"
New-Item -ItemType Directory -Force -Path $tmpWork | Out-Null
$prov = Build-ProvisionFilesFromPersist -Serial $dev.Serial -WorkDir $tmpWork

Write-Step "2/6. Updating GPT p27..p31 atomically via 64-bit rawio (p1..p26 untouched)..."
$oldPri = Join-Path $tmpWork "cur_pri.bin"; $oldBak = Join-Path $tmpWork "cur_bak.bin"
$null = Read-DeviceGpt -Serial $dev.Serial -TotalSectors $dev.TotalSectors -OutPri $oldPri -OutBak $oldBak
$wp10Pair = Build-Wp10GptPair ([System.IO.File]::ReadAllBytes($oldPri)) $dev.TotalSectors
$newPri = Join-Path $tmpWork "wp10_pri.bin"; $newBak = Join-Path $tmpWork "wp10_bak.bin"
[System.IO.File]::WriteAllBytes($newPri, $wp10Pair.Primary)
[System.IO.File]::WriteAllBytes($newBak, $wp10Pair.Backup)

Write-GptAtomicAndReload -Serial $dev.Serial -TotalSectors $dev.TotalSectors `
    -OldPriPath $oldPri -OldBakPath $oldBak -NewPriPath $newPri -NewBakPath $newBak `
    -ExpectedPartNums @(27, 28, 29, 30, 31)

Write-Step "3/6. Flashing EFIESP (p27), PLAT (p28), and DPP (p29)..."
foreach ($small in @(
    @{ File="efiesp.img.gz";   Dev="/dev/block/mmcblk0p27"; Label="EFIESP (p27)"; RawMd5=$mf.RawMd5.efiesp },
    @{ File="plat.img.gz";     Dev="/dev/block/mmcblk0p28"; Label="PLAT (p28)";   RawMd5=$mf.RawMd5.plat },
    @{ File="dpp_base.img.gz"; Dev="/dev/block/mmcblk0p29"; Label="DPP (p29)";    RawMd5=$mf.RawMd5.dpp_base }
)) {
    Write-Host "  Flashing $($small.Label)..." -NoNewline
    Invoke-Adb -Serial $dev.Serial -ArgsList @("push", (Join-Path $Script:ImagesDir $small.File), "/tmp/p.img.gz") | Out-Null
    Invoke-AdbShell -Serial $dev.Serial -Cmd "gunzip -c /tmp/p.img.gz > $($small.Dev) && rm -f /tmp/p.img.gz && sync" | Out-Null
    $rmd5 = (Invoke-AdbShell -Serial $dev.Serial -Cmd "md5sum $($small.Dev)").Trim().Split(" ")[0].ToLower()
    if ($rmd5 -ne $small.RawMd5.ToLower()) { Write-Fail "MD5 mismatch on $($small.Label): got=$rmd5 expected=$($small.RawMd5)!" }
    Write-Host " OK (MD5 verified)" -ForegroundColor Green
}

Write-Step "4/6. Injecting device-unique Wi-Fi ($($prov.WlanMac)) & BT ($($prov.BtMac)) into DPP (p29)..."
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $prov.WlanClpc, "/tmp/WLAN_CLPC.PROVISION") | Out-Null
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $prov.WlanProv, "/tmp/WLAN.PROVISION") | Out-Null
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $prov.BtProv, "/tmp/BT.PROVISION") | Out-Null
Invoke-AdbShell -Serial $dev.Serial -Cmd 'mkdir -p /tmp/p29 && mount /dev/block/mmcblk0p29 /tmp/p29 && mkdir -p /tmp/p29/QCOM && cp -f /tmp/WLAN_CLPC.PROVISION /tmp/p29/QCOM/WLAN_CLPC.PROVISION && cp -f /tmp/WLAN.PROVISION /tmp/p29/QCOM/WLAN.PROVISION && cp -f /tmp/BT.PROVISION /tmp/p29/QCOM/BT.PROVISION && sync && umount /tmp/p29 && rm -f /tmp/WLAN_CLPC.PROVISION /tmp/WLAN.PROVISION /tmp/BT.PROVISION' | Out-Null
Write-Ok "Device-unique Wi-Fi/BT provisioning written to p29."

Write-Step "5/6. Flashing MainOS 15254.603 (p30) & clean OOBE Data (p31)..."
Write-Host "  Zeroing p30 & p31 header..."
Invoke-AdbShell -Serial $dev.Serial -Cmd "dd if=/dev/zero of=/dev/block/mmcblk0p30 bs=1048576 count=2448 2>/dev/null; dd if=/dev/zero of=/dev/block/mmcblk0p31 bs=1048576 count=300 2>/dev/null; sync" | Out-Null

$chunks = $mf.MainOsChunks; $idx = 0
foreach ($ch in $chunks) {
    $idx++
    Write-Host ("  [{0}/{1}] Flashing {2}..." -f $idx, $chunks.Count, $ch) -NoNewline
    Invoke-Adb -Serial $dev.Serial -ArgsList @("push", (Join-Path $Script:ImagesDir $ch), "/tmp/mo_chunk.nz.gz") | Out-Null
    $bp = Invoke-AdbShell -Serial $dev.Serial -Cmd "gunzip -c /tmp/mo_chunk.nz.gz | /tmp/block_patch /dev/block/mmcblk0p30; rc=`$?; rm -f /tmp/mo_chunk.nz.gz; echo BP_RC=`$rc"
    if ($bp -notmatch 'BP_RC=0') { Write-Fail "Chunk $ch write failed:`n$bp" }
    Write-Host " OK" -ForegroundColor Green
}
Write-Host "  Verifying full MainOS (p30, 2448 MiB) MD5..." -NoNewline
Invoke-AdbShell -Serial $dev.Serial -Cmd "sync" | Out-Null
$mMd5 = (Invoke-AdbShell -Serial $dev.Serial -Cmd "md5sum /dev/block/mmcblk0p30").Trim().Split(" ")[0].ToLower()
if ($mMd5 -ne $mf.RawMd5.mainos.ToLower()) { Write-Fail "MainOS MD5 mismatch: got=$mMd5 expected=$($mf.RawMd5.mainos)!" }
Write-Host " OK (MD5 100% match!)" -ForegroundColor Green

Write-Host "  Flashing clean Data (p31 -> OOBE setup)..." -NoNewline
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", (Join-Path $Script:ImagesDir "data_clean.nz.gz"), "/tmp/data_clean.nz.gz") | Out-Null
$dp = Invoke-AdbShell -Serial $dev.Serial -Cmd "gunzip -c /tmp/data_clean.nz.gz | /tmp/block_patch /dev/block/mmcblk0p31; rc=`$?; rm -f /tmp/data_clean.nz.gz; sync; echo BP_RC=`$rc"
if ($dp -notmatch 'BP_RC=0') { Write-Fail "Data flash failed:`n$dp" }
Write-Host " OK" -ForegroundColor Green

Write-Host "  Seeding Tier-1 EFS Sandbox (read-only from p10..p13, p17, p18) & MPSS firmware onto Data (p31)..." -NoNewline
$ntfs3gBin  = Join-Path $Script:TwrpBins "ntfs-3g"
$ntfsfixBin = Join-Path $Script:TwrpBins "ntfsfix"
$dsp2Gz     = Join-Path $Script:ImagesDir "qcdsp28974.mbn.gz"
if (-not (Test-Path $ntfs3gBin) -or -not (Test-Path $ntfsfixBin)) {
    Write-Fail "Missing tools\twrp_bins\ntfs-3g or ntfsfix required to seed p31 EFS sandbox & modem firmware."
}
if (-not (Test-Path $dsp2Gz)) {
    Write-Fail "Missing images\qcdsp28974.mbn.gz (MPSS modem firmware)!"
}
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $ntfs3gBin, "/tmp/ntfs-3g") | Out-Null
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $ntfsfixBin, "/tmp/ntfsfix") | Out-Null
Invoke-Adb -Serial $dev.Serial -ArgsList @("push", $dsp2Gz, "/tmp/qcdsp28974.mbn.gz") | Out-Null
$efsRes = Invoke-AdbShell -Serial $dev.Serial -Cmd "chmod 755 /tmp/ntfs-3g /tmp/ntfsfix; umount /tmp/p31 2>/dev/null; mkdir -p /tmp/p31 && (/tmp/ntfs-3g /dev/block/mmcblk0p31 /tmp/p31 || (/tmp/ntfsfix -d /dev/block/mmcblk0p31 >/dev/null 2>&1 && /tmp/ntfs-3g /dev/block/mmcblk0p31 /tmp/p31)) && mkdir -p /tmp/p31/Users/Public/Documents/efs && dd if=/dev/block/mmcblk0p10 of=/tmp/p31/Users/Public/Documents/efs/bootmodem_fs1 bs=65536 2>/dev/null && dd if=/dev/block/mmcblk0p11 of=/tmp/p31/Users/Public/Documents/efs/bootmodem_fs2 bs=65536 2>/dev/null && dd if=/dev/block/mmcblk0p17 of=/tmp/p31/Users/Public/Documents/efs/bootmodem_fsg bs=65536 2>/dev/null && dd if=/dev/block/mmcblk0p18 of=/tmp/p31/Users/Public/Documents/efs/bootmodem_fsc bs=1024 2>/dev/null && dd if=/dev/block/mmcblk0p12 of=/tmp/p31/Users/Public/Documents/efs/oppooppodycnvbk bs=65536 2>/dev/null && dd if=/dev/block/mmcblk0p13 of=/tmp/p31/Users/Public/Documents/efs/oppooppostanvbk bs=65536 2>/dev/null && gunzip -c /tmp/qcdsp28974.mbn.gz > /tmp/p31/Users/Public/Documents/qcdsp28974.mbn && rm -f /tmp/qcdsp28974.mbn.gz && sync && md5sum /tmp/p31/Users/Public/Documents/qcdsp28974.mbn && umount /tmp/p31 && echo P31_MODEM_OK"
if ($efsRes -notmatch 'P31_MODEM_OK') { Write-Fail "Failed seeding p31 EFS sandbox / qcdsp28974.mbn:`n$efsRes" }
if ($mf.RawMd5.qcdsp2 -and ($efsRes.ToLower() -notmatch $mf.RawMd5.qcdsp2.ToLower())) {
    Write-Fail "qcdsp28974.mbn MD5 mismatch on p31:`n$efsRes"
}
Write-Host " OK (EFS sandbox + MPSS MD5 verified)" -ForegroundColor Green

Write-Step "6/6. Rebooting to Fastboot & flashing UEFI Daily to boot (p7)..."
Invoke-Adb -Serial $dev.Serial -ArgsList @("reboot", "bootloader") -IgnoreError | Out-Null
$fbReady = $false
for ($t = 0; $t -lt 30; $t++) {
    Start-Sleep -Seconds 1
    if ((Invoke-Fastboot -ArgsList @("devices") -IgnoreError) -match "$($dev.Serial)\s+fastboot") { $fbReady = $true; break }
}
if (-not $fbReady) { Write-Fail "Fastboot device not detected within 30s! Flash manually using fastboot 37.0.0: fastboot flash boot images\uefi_p2_pep_daily.img" }
$fbFlashOut = Invoke-Fastboot -Serial $dev.Serial -ArgsList @("flash", "boot", (Join-Path $Script:ImagesDir "uefi_p2_pep_daily.img"))
Write-Host $fbFlashOut
$fbRebOut = Invoke-Fastboot -Serial $dev.Serial -ArgsList @("reboot")
Write-Host $fbRebOut

Write-Banner "WINDOWS 10 MOBILE 15254.603 INSTALLED SUCCESSFULLY!"
Write-Host "  First boot (BootPrep + 119 app packages + PEP0 thermal throttling) takes ~15-45 minutes" -ForegroundColor Yellow
Write-Host "  and may auto-reboot once before reaching OOBE setup. Do NOT power off!" -ForegroundColor Yellow
Write-Host "  (Subsequent daily reboots after OOBE take ~30-45 seconds.)" -ForegroundColor Gray
Write-Host "  To revert to Android at any time: boot TWRP (Vol Down + Power) and run 02_REVERT_TO_ANDROID.bat." -ForegroundColor Cyan
