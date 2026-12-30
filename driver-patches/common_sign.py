#!/usr/bin/env python3
"""Shared PE checksum recomputation and optional Authenticode SHA256 signing helper."""
import hashlib, os, platform, struct, subprocess

def strip_sig_and_rechecksum(data: bytearray) -> int:
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    opt = pe_off + 24
    sec_off, sec_sz = struct.unpack_from("<II", data, opt + 128)
    if sec_off and sec_off + sec_sz == len(data):
        del data[sec_off:]
    struct.pack_into("<II", data, opt + 128, 0, 0)
    struct.pack_into("<I", data, opt + 64, 0)
    ck = 0
    for i in range(0, len(data), 2):
        w = data[i] | ((data[i + 1] if i + 1 < len(data) else 0) << 8)
        ck += w
        ck = (ck & 0xFFFF) + (ck >> 16)
    ck = (ck & 0xFFFF) + (ck >> 16) + len(data)
    ck &= 0xFFFFFFFF
    struct.pack_into("<I", data, opt + 64, ck)
    return ck

def sign_pe_file(path: str, cert_thumbprint: str = None):
    if not cert_thumbprint:
        print(f"  [INFO] No --cert thumbprint provided; output left unsigned: {path}")
        return
    if platform.system() != "Windows":
        print(f"  [INFO] Non-Windows host: sign '{path}' on Windows with Set-AuthenticodeSignature or osslsigncode.")
        return
    ps = (
        f"$c = Get-Item 'Cert:\\CurrentUser\\My\\{cert_thumbprint}'; "
        f"$r = Set-AuthenticodeSignature -FilePath '{path}' -Certificate $c -HashAlgorithm SHA256; "
        f"$s = Get-AuthenticodeSignature '{path}'; "
        f"if ($s.SignerCertificate.Thumbprint -ne '{cert_thumbprint}') {{ throw ('Sign failed: ' + $s.StatusMessage) }}; "
        f"Write-Host ('  [SIGNED] SHA256 Thumbprint=' + $s.SignerCertificate.Thumbprint)"
    )
    subprocess.run(["powershell", "-NoProfile", "-Command", ps], check=True)

def md5_file(path: str) -> str:
    return hashlib.md5(open(path, "rb").read()).hexdigest()
