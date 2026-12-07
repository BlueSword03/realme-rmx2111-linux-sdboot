#!/usr/bin/env bash
# ============================================================================
# RMX2111 Boot-Switch: Prepare exact 32 MiB boot_android.img & boot_linux.img
#
# - boot_android.img : copy of backup/critical/boot.img (exact 33,554,432 B)
# - boot_linux.img   : copy of boot_sdboot_vt.img zero-padded to 33,554,432 B
#                      (wipes any stale AVB0/AVBf footer left by Android boot!)
# - SHA256SUMS       : authoritative SHA256 checksums for both 32 MiB images
# ============================================================================
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
HOST_ROOT="${HOST_ROOT:-/home/bluesword/Projects/Realme_V5}"

SRC_ANDROID="${SRC_ANDROID:-$HOST_ROOT/backup/critical/boot.img}"
SRC_LINUX="${SRC_LINUX:-$REPO_ROOT/sdboot/build/boot_sdboot_vt.img}"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/build/images}"
BOOT_PART_BYTES=33554432

say() { printf '\033[1;34m==> %s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '  \033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

[[ -f "$SRC_ANDROID" ]] || die "Android boot.img not found: $SRC_ANDROID"
[[ -f "$SRC_LINUX" ]]   || die "Linux boot_sdboot_vt.img not found: $SRC_LINUX"

mkdir -p "$OUT_DIR"

say "Preparing exact 32 MiB boot images in $OUT_DIR"

python3 - "$SRC_ANDROID" "$SRC_LINUX" "$OUT_DIR" "$BOOT_PART_BYTES" <<'PYEOF'
import hashlib, os, struct, sys

src_android, src_linux, out_dir, part_bytes = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4])

def inspect_boot(data, label):
    if len(data) < 2048:
        raise SystemExit(f"{label}: file too small ({len(data)} bytes)")
    if data[:8] != b"ANDROID!":
        raise SystemExit(f"{label}: invalid magic {data[:8]!r}, expected b'ANDROID!'")
    if len(data) > part_bytes:
        raise SystemExit(f"{label}: size {len(data)} exceeds partition size {part_bytes}")
    ks, ka, rs, ra, ss, sa, tg, pg, hv, osr = struct.unpack("<10I", data[8:48])
    dtb_sz = struct.unpack("<I", data[1648:1652])[0] if hv >= 2 else 0
    return {
        "orig_size": len(data),
        "kernel_size": ks,
        "ramdisk_size": rs,
        "dtb_size": dtb_sz,
        "page_size": pg,
        "header_version": hv,
        "avb0": data.rfind(b"AVB0"),
        "avbf": data.rfind(b"AVBf"),
    }

def write_padded(src_path, dst_path, label):
    raw = open(src_path, "rb").read()
    info = inspect_boot(raw, label)
    if len(raw) < part_bytes:
        padded = raw + b"\x00" * (part_bytes - len(raw))
    else:
        padded = raw
    assert len(padded) == part_bytes
    tmp = dst_path + ".tmp"
    with open(tmp, "wb") as f:
        f.write(padded)
        f.flush()
        os.fsync(f.fileno())
    os.replace(tmp, dst_path)
    sha = hashlib.sha256(padded).hexdigest()
    print(f"  {os.path.basename(dst_path)}: orig={info['orig_size']} -> padded={len(padded)} "
          f"(kernel={info['kernel_size']}, ramdisk={info['ramdisk_size']}, dtb={info['dtb_size']}, "
          f"avbf={info['avbf']})")
    print(f"    sha256: {sha}")
    return sha, info

sha_android, info_a = write_padded(src_android, os.path.join(out_dir, "boot_android.img"), "android")
sha_linux,   info_l = write_padded(src_linux,   os.path.join(out_dir, "boot_linux.img"),   "linux")

if sha_android == sha_linux:
    raise SystemExit("ERROR: boot_android.img and boot_linux.img are identical!")
if info_l["avbf"] != -1:
    raise SystemExit("ERROR: boot_linux.img unexpectedly contains AVBf footer!")

sums_path = os.path.join(out_dir, "SHA256SUMS")
with open(sums_path, "w", encoding="utf-8") as f:
    f.write(f"{sha_android}  boot_android.img\n")
    f.write(f"{sha_linux}  boot_linux.img\n")

meta_path = os.path.join(out_dir, "boot-meta.env")
with open(meta_path, "w", encoding="utf-8") as f:
    f.write(f"BOOT_PART_BYTES={part_bytes}\n")
    f.write(f"ANDROID_SHA256={sha_android}\n")
    f.write(f"ANDROID_RAMDISK_SIZE={info_a['ramdisk_size']}\n")
    f.write(f"LINUX_SHA256={sha_linux}\n")
    f.write(f"LINUX_RAMDISK_SIZE={info_l['ramdisk_size']}\n")
PYEOF

(cd "$OUT_DIR" && sha256sum -c SHA256SUMS)
ok "Boot images prepared and verified in $OUT_DIR"
