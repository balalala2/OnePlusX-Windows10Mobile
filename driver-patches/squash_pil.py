#!/usr/bin/env python3
"""squash_pil.py — pure-Python equivalent of linux-msm/pil-squasher.

Gộp ảnh PIL Qualcomm đã tách (<name>.mdt + <name>.bNN) thành 1 file ELF .mbn
duy nhất (như qcpil.sys của Windows Phone cần), giữ NGUYÊN chữ ký/hash segment.

Thuật toán (khớp pil-squasher.c):
  * Đọc ELF header + bảng program header từ .mdt (ELF32 hoặc ELF64, LE).
  * Với mỗi phdr i có p_filesz > 0: lấy dữ liệu từ <name>.bNN (NN = i, 2 chữ số);
    nếu không có .bNN thì lấy từ chính .mdt tại p_offset (trường hợp .mdt chứa
    cả segment, ví dụ hash segment) — nếu vẫn không đủ thì báo lỗi.
  * Ghi dữ liệu đó vào file đầu ra tại đúng p_offset (vùng trống = 0x00).
  * phdr có p_filesz == 0 bị bỏ qua (không có .bNN tương ứng).

Usage:
  python -I tools/squash_pil.py <in.mdt> <out.mbn>          # squash
  python -I tools/squash_pil.py --info <in.mdt|in.mbn> ...  # chỉ in bảng phdr
  python -I tools/squash_pil.py --onyx <image_dir> <out_dir> [--json out.json]
        # squash adsp/wcnss/mba/modem của OnePlus X → qc*8974.mbn và kiểm tra
        # carve-out so với DDR hole 0x05A00000-0x0D200000.

Không phụ thuộc thư viện ngoài (chỉ stdlib).
"""
import argparse
import hashlib
import json
import os
import struct
import sys

PT_NAMES = {0: "NULL", 1: "LOAD", 2: "DYNAMIC", 3: "INTERP", 4: "NOTE", 6: "PHDR", 7: "TLS"}
EM_NAMES = {0x28: "ARM", 0xA4: "QDSP6", 0xB7: "AARCH64"}

# Qualcomm segment flags (p_flags bit 24-26 = segment type, bit 27 = relocatable)
QC_SEG_TYPE_MASK = 0x07000000
QC_SEG_TYPE_SHIFT = 24
QC_SEG_TYPES = {0: "L4", 1: "AMSS", 2: "HASH", 3: "BOOT", 4: "L4BSP", 5: "SWAPPED", 6: "SWAP_POOL", 7: "PHDR"}
QC_RELOCATABLE = 0x08000000

# OnePlus X → tên file Windows Phone (theo docs/driver_tz_strategy.md, T-C3)
ONYX_MAP = [
    ("adsp", "qcadsp8974.mbn"),
    ("wcnss", "qcwcnss8974.mbn"),
    ("mba", "qcdsp1v28974.mbn"),
    ("modem", "qcdsp28974.mbn"),
]
ONYX_HOLE = (0x05A00000, 0x0D200000)  # msm8974pro.dtsi:1759 memblock-remove hole #1


class Elf:
    def __init__(self, data, path):
        if data[:4] != b"\x7fELF":
            raise ValueError(f"{path}: không phải ELF")
        self.path = path
        self.cls = data[4]  # 1 = ELF32, 2 = ELF64
        if data[5] != 1:
            raise ValueError(f"{path}: chỉ hỗ trợ little-endian")
        if self.cls == 1:
            (self.e_type, self.e_machine, _, self.e_entry, self.e_phoff, _, self.e_flags,
             _, self.e_phentsize, self.e_phnum) = struct.unpack_from("<HHIIIIIHHH", data, 16)
            fmt = "<IIIIIIII"  # type off vaddr paddr filesz memsz flags align
        elif self.cls == 2:
            (self.e_type, self.e_machine, _, self.e_entry, self.e_phoff, _, self.e_flags,
             _, self.e_phentsize, self.e_phnum) = struct.unpack_from("<HHIQQQIHHH", data, 16)
            fmt = "<IIQQQQQQ"  # type flags off vaddr paddr filesz memsz align
        else:
            raise ValueError(f"{path}: EI_CLASS không hợp lệ {self.cls}")
        self.phdrs = []
        for i in range(self.e_phnum):
            off = self.e_phoff + i * self.e_phentsize
            if off + struct.calcsize(fmt) > len(data):
                raise ValueError(f"{path}: bảng phdr bị cắt (phdr {i})")
            v = struct.unpack_from(fmt, data, off)
            if self.cls == 1:
                p = dict(type=v[0], offset=v[1], vaddr=v[2], paddr=v[3], filesz=v[4],
                         memsz=v[5], flags=v[6], align=v[7])
            else:
                p = dict(type=v[0], flags=v[1], offset=v[2], vaddr=v[3], paddr=v[4],
                         filesz=v[5], memsz=v[6], align=v[7])
            p["index"] = i
            self.phdrs.append(p)

    @staticmethod
    def qc_type(p):
        return (p["flags"] & QC_SEG_TYPE_MASK) >> QC_SEG_TYPE_SHIFT

    def is_loadable(self, p):
        """Segment thực sự được nạp vào RAM (PT_LOAD, không phải hash/phdr, memsz>0)."""
        return p["type"] == 1 and p["memsz"] > 0 and self.qc_type(p) not in (2, 7)

    def load_range(self):
        segs = [p for p in self.phdrs if self.is_loadable(p)]
        if not segs:
            return None
        lo = min(p["paddr"] for p in segs)
        hi = max(p["paddr"] + p["memsz"] for p in segs)
        return lo, hi

    def hash_segment(self):
        for p in self.phdrs:
            if self.qc_type(p) == 2:
                return p
        return None

    def relocatable(self):
        segs = [p for p in self.phdrs if self.is_loadable(p)]
        return bool(segs) and all(p["flags"] & QC_RELOCATABLE for p in segs)


def squash(mdt_path, out_path):
    with open(mdt_path, "rb") as f:
        mdt = f.read()
    elf = Elf(mdt, mdt_path)
    base = mdt_path[:-4] if mdt_path.lower().endswith(".mdt") else mdt_path
    out = bytearray()
    used = []
    for p in elf.phdrs:
        if p["filesz"] == 0:
            continue
        seg_path = f"{base}.b{p['index']:02d}"
        if os.path.exists(seg_path):
            with open(seg_path, "rb") as f:
                seg = f.read()
            src = os.path.basename(seg_path)
        elif p["offset"] + p["filesz"] <= len(mdt):
            seg = mdt[p["offset"]:p["offset"] + p["filesz"]]
            src = os.path.basename(mdt_path) + f"@0x{p['offset']:x}"
        else:
            raise FileNotFoundError(f"thiếu {seg_path} cho phdr {p['index']} (filesz 0x{p['filesz']:x})")
        if len(seg) < p["filesz"]:
            raise ValueError(f"{src}: chỉ có {len(seg)} byte < p_filesz 0x{p['filesz']:x}")
        if len(seg) > p["filesz"]:
            print(f"  ! {src}: {len(seg)} byte > p_filesz 0x{p['filesz']:x}, cắt bớt", file=sys.stderr)
            seg = seg[:p["filesz"]]
        end = p["offset"] + len(seg)
        if end > len(out):
            out.extend(b"\x00" * (end - len(out)))
        out[p["offset"]:end] = seg
        used.append(src)
    # Sanity: ELF header + phdr table trong output phải trùng .mdt
    hdr_len = elf.e_phoff + elf.e_phnum * elf.e_phentsize
    if bytes(out[:hdr_len]) != mdt[:hdr_len]:
        raise ValueError(f"{out_path}: header sau squash khác .mdt — kiểm tra lại b00")
    with open(out_path, "wb") as f:
        f.write(out)
    return elf, len(out), used, hashlib.sha256(out).hexdigest()


def fmt_phdrs(elf):
    lines = ["| # | type | QC type | flags | p_offset | p_vaddr | p_paddr | p_filesz | p_memsz | align |",
             "|---|---|---|---|---|---|---|---|---|---|"]
    for p in elf.phdrs:
        lines.append(
            f"| {p['index']} | {PT_NAMES.get(p['type'], hex(p['type']))} | "
            f"{QC_SEG_TYPES.get(Elf.qc_type(p), '?')}{' R' if p['flags'] & QC_RELOCATABLE else ''} | "
            f"`0x{p['flags']:08X}` | `0x{p['offset']:08X}` | `0x{p['vaddr']:08X}` | `0x{p['paddr']:08X}` | "
            f"`0x{p['filesz']:X}` | `0x{p['memsz']:X}` | `0x{p['align']:X}` |")
    return "\n".join(lines)


def describe(elf):
    rng = elf.load_range()
    h = elf.hash_segment()
    d = dict(
        machine=EM_NAMES.get(elf.e_machine, hex(elf.e_machine)),
        e_entry=f"0x{elf.e_entry:08X}",
        e_flags=f"0x{elf.e_flags:08X}",
        phnum=elf.e_phnum,
        relocatable=elf.relocatable(),
        load_start=f"0x{rng[0]:08X}" if rng else None,
        load_end=f"0x{rng[1]:08X}" if rng else None,
        load_size=f"0x{rng[1] - rng[0]:X}" if rng else None,
        hash_paddr=f"0x{h['paddr']:08X}" if h else None,
        in_onyx_hole=bool(rng) and ONYX_HOLE[0] <= rng[0] and rng[1] <= ONYX_HOLE[1],
    )
    return d


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--info", action="store_true", help="chỉ in bảng phdr của các file")
    ap.add_argument("--onyx", action="store_true", help="squash 4 ảnh PIL của OnePlus X")
    ap.add_argument("--json", help="(với --onyx) ghi kết quả JSON")
    ap.add_argument("paths", nargs="+")
    a = ap.parse_args()

    if a.info:
        for path in a.paths:
            with open(path, "rb") as f:
                elf = Elf(f.read(), path)
            print(f"## {path}\n{json.dumps(describe(elf), indent=2)}\n{fmt_phdrs(elf)}\n")
        return 0

    if a.onyx:
        if len(a.paths) != 2:
            ap.error("--onyx cần <image_dir> <out_dir>")
        img_dir, out_dir = a.paths
        os.makedirs(out_dir, exist_ok=True)
        results = {}
        for name, out_name in ONYX_MAP:
            out_path = os.path.join(out_dir, out_name)
            elf, size, used, sha = squash(os.path.join(img_dir, name + ".mdt"), out_path)
            d = describe(elf)
            d.update(output=out_name, size=size, sha256=sha, sources=used)
            results[name] = d
            print(f"{name:6s} -> {out_name:18s} {size:>10d} B  entry {d['e_entry']}  "
                  f"load {d['load_start']}-{d['load_end']} ({d['load_size']})  "
                  f"reloc={d['relocatable']}  in_hole={d['in_onyx_hole']}")
            print(fmt_phdrs(elf) + "\n")
        if a.json:
            with open(a.json, "w", encoding="utf-8") as f:
                json.dump(results, f, indent=2)
        return 0

    if len(a.paths) != 2:
        ap.error("cần <in.mdt> <out.mbn>")
    elf, size, used, sha = squash(*a.paths)
    print(f"{a.paths[1]}: {size} B sha256 {sha}  (từ {', '.join(used)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
