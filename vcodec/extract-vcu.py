#!/usr/bin/env python3
"""Extract the minimal isolated 32-bit Bionic vpud runtime (/opt/rmx-vcu)
from local Android 13 EROFS partition backups (vendor.img + system.img).

No proprietary binaries are stored in this repository; run this script locally
against your own device backups to generate rmx-vcu.tar.gz (~6 MiB).

Usage:
  python3 vcodec/extract-vcu.py --logical-dir ../backup/logical --out rmx-vcu.tar.gz
"""
import argparse
import os
import re
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path

SEARCH_DIRS = {
    "vendor": ["/lib", "/lib/mt6853", "/lib/hw"],
    "system": ["/system/lib/bootstrap", "/system/lib", "/system/lib/vndk-sp-31", "/system/lib/vndk-31"],
    "system_ext": ["/lib"],
    "odm": ["/lib"],
}

SEED_LIBS = [
    "libmtk_drvb.so",
    "libh264dec_sa.ca7.so",
    "libh264dec_sd.ca7.so",
    "libh264dec_se.ca7.so",
    "libHEVCdec_sa.ca7.android.so",
    "libvp8dec_sa.ca7.so",
    "libvp9dec_sa.ca7.so",
    "libh264enc_sa.ca7.so",
    "libhevce_sb.ca7.android.so",
    "libmp4enc_sa.ca7.so",
    "libvp8enc_sa.ca7.so",
]


def erofs_ls(img: Path, path: str):
    if not img.exists():
        return []
    r = subprocess.run(["dump.erofs", "--ls", f"--path={path}", str(img)], capture_output=True, text=True)
    if r.returncode != 0:
        return []
    entries = []
    for line in r.stdout.splitlines():
        m = re.match(r"^\s*\d+\s+(\d+)\s+(.+)$", line)
        if m:
            ftype, name = int(m.group(1)), m.group(2).strip()
            if name not in (".", ".."):
                entries.append((ftype, name))
    return entries


def erofs_cat_bytes(img: Path, path: str) -> bytes:
    r = subprocess.run(["dump.erofs", "--cat", f"--path={path}", str(img)], capture_output=True)
    return r.stdout if r.returncode == 0 else b""


def get_needed(elf_path: Path):
    r = subprocess.run(["readelf", "-d", str(elf_path)], capture_output=True, text=True)
    return re.findall(r"\[([^\]]+\.so[^\]]*)\]", r.stdout)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--logical-dir", required=True, help="Directory containing vendor.img & system.img (EROFS)")
    ap.add_argument("--props-so", default="", help="Optional path to prebuilt librmx_vpud_props.so to embed")
    ap.add_argument("--out", default="rmx-vcu.tar.gz", help="Output tarball path")
    args = ap.parse_args()

    logical = Path(args.logical_dir)
    imgs = [(n, logical / f"{n}.img") for n in ("vendor", "system", "system_ext", "odm")]
    for req in ("vendor.img", "system.img"):
        if not (logical / req).exists():
            raise SystemExit(f"Missing required image: {logical / req}")

    lib_index = {}
    for iname, ipath in imgs:
        for d in SEARCH_DIRS[iname]:
            for ftype, name in erofs_ls(ipath, d):
                if name.endswith(".so"):
                    lib_index.setdefault(name, []).append((iname, ipath, f"{d}/{name}", ftype))

    tmp = Path(tempfile.mkdtemp(prefix="rmx_vcu_"))
    try:
        out = tmp / "rmx-vcu"
        out.mkdir()

        def write_file(rel: str, data: bytes, mode: int = 0o644) -> Path:
            p = out / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_bytes(data)
            os.chmod(p, mode)
            return p

        linker_data = erofs_cat_bytes(logical / "system.img", "/system/bin/bootstrap/linker")
        vpud_data = erofs_cat_bytes(logical / "vendor.img", "/bin/vpud")
        if not linker_data or not vpud_data:
            raise SystemExit("Failed to extract /system/bin/bootstrap/linker or /vendor/bin/vpud")
        write_file("system/bin/linker", linker_data, 0o755)
        vpud_p = write_file("vendor/bin/vpud", vpud_data, 0o755)

        resolved = {}
        missing = []
        queue = [("vpud", vpud_p)]

        def resolve_lib(lib: str):
            if lib in resolved:
                return True
            cands = lib_index.get(lib, [])

            def score(x):
                iname, _, full_p, ftype = x
                return (
                    0 if ftype == 1 else 1,
                    0 if "/bootstrap/" in full_p else (1 if iname == "vendor" else (2 if full_p.startswith("/system/lib/") and "vndk" not in full_p else 3)),
                )

            for iname, ipath, full_p, ftype in sorted(cands, key=score):
                if ftype == 1:
                    data = erofs_cat_bytes(ipath, full_p)
                    if data[:4] == b"\x7fELF":
                        p = write_file(f"lib/{lib}", data, 0o644)
                        resolved[lib] = f"{iname}:{full_p}"
                        queue.append((lib, p))
                        return True
                elif ftype == 7:
                    target = erofs_cat_bytes(ipath, full_p).decode("utf-8", "replace").strip()
                    tpath = os.path.normpath(os.path.join(os.path.dirname(full_p), target))
                    data = erofs_cat_bytes(ipath, tpath)
                    if data[:4] == b"\x7fELF":
                        p = write_file(f"lib/{lib}", data, 0o644)
                        resolved[lib] = f"{iname}:{full_p} -> {tpath}"
                        queue.append((lib, p))
                        return True
            missing.append(lib)
            return False

        for s in SEED_LIBS:
            resolve_lib(s)
        while queue:
            _, fpath = queue.pop(0)
            for dep in get_needed(fpath):
                if dep not in resolved:
                    resolve_lib(dep)

        if args.props_so:
            shutil.copy2(args.props_so, out / "lib/librmx_vpud_props.so")

        (out / "system/lib").symlink_to("../lib")
        (out / "vendor/lib").symlink_to("../lib")

        out_tar = Path(args.out)
        with tarfile.open(out_tar, "w:gz") as tf:
            tf.add(out, arcname="rmx-vcu")

        print(f"Extracted {len(resolved)} libs (missing={missing}) -> {out_tar} ({out_tar.stat().st_size/1048576:.2f} MiB)")
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
