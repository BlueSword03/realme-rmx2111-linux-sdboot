#!/usr/bin/env python3
"""Extract the minimal isolated 64-bit Bionic mnld GNSS runtime (/opt/rmx-gnss)
from local Android 13 EROFS partition backups (vendor.img + system.img).

No proprietary binaries are stored in this repository; run this script locally
against your own device backups to generate rmx-gnss.tar.gz.

Usage:
  python3 gnss/extract-gnss.py --logical-dir ../backup/logical --out rmx-gnss.tar.gz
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
    "vendor": ["/lib64", "/lib64/hw"],
    "system": [
        "/system/lib64/bootstrap",
        "/system/lib64",
        "/system/lib64/vndk-sp-31",
        "/system/lib64/vndk-31",
        "/system/lib64/vndk-sp-30",
        "/system/lib64/vndk-30",
    ],
    "system_ext": ["/lib64"],
    "odm": ["/lib64"],
}

SEED_LIBS = [
    "libmnl.so",
    "libmtk_drvb.so",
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
    ap.add_argument("--props-so", default="", help="Optional path to prebuilt librmx_mnld_props.so to embed")
    ap.add_argument("--out", default="rmx-gnss.tar.gz", help="Output tarball path")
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

    tmp = Path(tempfile.mkdtemp(prefix="rmx_gnss_"))
    try:
        out = tmp / "rmx-gnss"
        (out / "vendor" / "bin").mkdir(parents=True)
        (out / "vendor" / "etc").mkdir(parents=True)
        (out / "system" / "bin").mkdir(parents=True)
        (out / "lib64").mkdir(parents=True)

        # 1. Extract 64-bit linker64
        linker_bytes = b""
        for cand in ("/system/bin/bootstrap/linker64", "/system/bin/linker64"):
            b = erofs_cat_bytes(logical / "system.img", cand)
            if b[:4] == b"\x7fELF":
                linker_bytes = b
                break
        if not linker_bytes:
            raise SystemExit("Failed to extract ELF64 linker64 from system.img")
        linker_path = out / "system" / "bin" / "linker64"
        linker_path.write_bytes(linker_bytes)
        linker_path.chmod(0o755)

        # 2. Extract mnld
        mnld_bytes = erofs_cat_bytes(logical / "vendor.img", "/bin/mnld")
        if mnld_bytes[:4] != b"\x7fELF":
            raise SystemExit("Failed to extract /bin/mnld from vendor.img")
        mnld_path = out / "vendor" / "bin" / "mnld"
        mnld_path.write_bytes(mnld_bytes)
        mnld_path.chmod(0o755)

        # 3. Extract MNL_Config.xml
        cfg_bytes = erofs_cat_bytes(logical / "vendor.img", "/etc/MNL_Config.xml")
        if cfg_bytes:
            (out / "vendor" / "etc" / "MNL_Config.xml").write_bytes(cfg_bytes)

        # 4. Recursive DT_NEEDED closure
        queue = list(get_needed(mnld_path)) + list(SEED_LIBS)
        seen = set()
        missing = []
        while queue:
            lib = queue.pop(0)
            if lib in seen:
                continue
            seen.add(lib)
            cands = lib_index.get(lib)
            if not cands:
                missing.append(lib)
                continue
            extracted = False
            for iname, ipath, fullp, _ in cands:
                b = erofs_cat_bytes(ipath, fullp)
                if b[:4] == b"\x7fELF":
                    dst = out / "lib64" / lib
                    dst.write_bytes(b)
                    dst.chmod(0o644)
                    for dep in get_needed(dst):
                        if dep not in seen:
                            queue.append(dep)
                    extracted = True
                    break
            if not extracted:
                missing.append(lib)

        if args.props_so:
            src_so = Path(args.props_so)
            if not src_so.exists():
                raise SystemExit(f"Missing --props-so: {src_so}")
            shutil.copy2(src_so, out / "lib64" / "librmx_mnld_props.so")
            (out / "lib64" / "librmx_mnld_props.so").chmod(0o755)

        out_tar = Path(args.out)
        out_tar.parent.mkdir(parents=True, exist_ok=True)
        with tarfile.open(out_tar, "w:gz") as tf:
            tf.add(out, arcname="rmx-gnss")

        libs = list((out / "lib64").glob("*.so"))
        total_b = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
        print(f"OK: {out_tar} ({out_tar.stat().st_size / 1048576:.2f} MiB compressed, "
              f"{total_b / 1048576:.2f} MiB raw, {len(libs)} libs)")
        if missing:
            print("NOTE: unresolved optional libs:", ", ".join(sorted(set(missing))))
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
