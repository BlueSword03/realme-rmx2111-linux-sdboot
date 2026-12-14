#!/usr/bin/env python3
"""离线下载 Alpine 包及其依赖到 rootfs

用法:
  python3 addpkgs.py git vim gcc make
"""
import re, os, sys, json, urllib.request, tarfile

A = "https://dl-cdn.alpinelinux.org/alpine/v3.20"
BASE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PKGS = os.path.join(BASE, "alpine", "pkgs")
RFS = os.path.join(BASE, "out", "alpine_rootfs")

SO = {
 "libc.musl-aarch64.so.1": None, "ld-linux-aarch64.so.1": None,
 "libssl.so.3":"libssl3", "libcrypto.so.3":"libcrypto3",
 "libbz2.so.1":"libbz2", "libexpat.so.1":"expat", "libffi.so.8":"libffi",
 "libgdbm.so.6":"gdbm", "libgdbm_compat.so.4":"gdbm",
 "liblzma.so.5":"xz-libs", "libmpdec.so.4":"mpdecimal",
 "libncursesw.so.6":"ncurses-libs", "libpanelw.so.6":"ncurses-libs",
 "libformw.so.6":"ncurses-libs", "libmenuw.so.6":"ncurses-libs",
 "libreadline.so.8":"readline", "libz.so.1":"zlib",
 "libsqlite3.so.0":"sqlite-libs", "libuuid.so.1":"util-linux",
 "libcrypt.so.1":"libxcrypt", "libpcre2-8.so.0":"pcre2",
 "libcurl.so.4":"curl", "libstdc++.so.6":"libstdc++",
 "libgcc_s.so.1":"libgcc", "libasan.so":"libasan",
 "libacl.so.1":"acl-libs", "libattr.so.1":"attr",
 "liblz4.so.1":"lz4-libs", "libzstd.so.1":"zstd-libs",
 "libdeflate.so.0":"libdeflate", "libproc2.so.0":"procps-ng",
 "libblkid.so.1":"blkid", "libmount.so.1":"libmount",
 "libedit.so.0":"libedit", "libxml2.so.2":"libxml2",
 "libarchive.so.13":"libarchive", "libbsd.so.0":"libbsd",
 "libmd.so.0":"libmd", "libpsl.so.5":"libpsl",
 "libidn2.so.0":"libidn2", "libunistring.so.5":"libunistring",
 "libnghttp2.so.14":"nghttp2-libs", "libnghttp3.so.9":"libnghttp3",
 "libcares.so.2":"c-ares", "libcares.so.2.1.0":"c-ares",
 "libssh2.so.1":"libssh2", "libpsl.so.5":"libpsl",
 "libgssapi_krb5.so.2":"krb5-libs", "libkrb5.so.3":"krb5-libs",
 "libk5crypto.so.3":"krb5-libs", "libcom_err.so.2":"libcom_err",
 "libkrb5support.so.0":"krb5-libs", "libkeyutils.so.1":"keyutils-libs",
 "libngtcp2.so.16":"libngtcp2-crypto-ossl", "libbrotlidec.so.1":"brotli-libs",
 "libbrotlicommon.so.1":"brotli-libs", "libintl.so.8":"gettext-libs",
 "libmpfr.so.6":"mpfr4", "libgmp.so.10":"gmp", "libmpc.so.3":"mpc1",
 "libisl.so.23":"isl25", "libsemaphore.so.1":"gcc", "libmagic.so.1":"file",
 "libpipeline.so.1":"libpipeline", "libpopt.so.0":"popt",
 "libacl.so":"acl-libs", "libselinux.so.1":"libselinux",
 "libpcre.so.1":"pcre", "libtirpc.so.3":"libtirpc",
 "libnsl.so.2":"libnsl", "libeconf.so.0":"libeconf",
 "libcap.so.2":"libcap", "libcap-ng.so.0":"libcap-ng",
}

def load_index():
    cache = "/tmp/alpine_idx.json"
    if os.path.exists(cache):
        return json.load(open(cache))
    idx = {}
    for repo in ("main", "community"):
        html = urllib.request.urlopen(f"{A}/{repo}/aarch64/", timeout=40).read().decode('utf-8','ignore')
        for m in re.finditer(r'href="([^"]+\.apk)"', html):
            f = m.group(1); base = f[:-4]
            mm = re.match(r'(.+?)-(\d[^-]*)-r\d+$', base)
            if mm: idx.setdefault(mm.group(1), []).append(f)
    json.dump(idx, open(cache, "w"))
    return idx

def resolve(dep, idx):
    if dep.startswith("so:"):
        return SO.get(dep[3:])
    if dep.startswith("/"): return None
    name = re.split(r'[<>=~]', dep)[0].strip()
    return name if name in idx else None

def fetch(name, idx):
    """下载单包，返回路径"""
    if name not in idx: return None
    fname = sorted(idx[name])[-1]
    path = os.path.join(PKGS, fname)
    if os.path.exists(path): return path
    for repo in ("main", "community"):
        try:
            u = f"{A}/{repo}/aarch64/{fname}"
            data = urllib.request.urlopen(u, timeout=90).read()
            open(path, "wb").write(data)
            return path
        except Exception:
            continue
    return None

def deps_of(path):
    try:
        t = tarfile.open(path)
        pi = t.extractfile('.PKGINFO').read().decode()
        t.close()
        return [l.split("=",1)[1].strip() for l in pi.splitlines() if l.startswith("depend =")]
    except Exception:
        return []

def main(targets):
    idx = load_index()
    os.makedirs(PKGS, exist_ok=True)
    os.makedirs(RFS, exist_ok=True)

    queue = list(targets)
    seen, ok, failed = set(), [], []

    while queue:
        pkg = queue.pop(0)
        if pkg in seen: continue
        seen.add(pkg)
        p = fetch(pkg, idx)
        if not p:
            failed.append(pkg); continue
        ok.append((pkg, p))
        for d in deps_of(p):
            r = resolve(d, idx)
            if r and r not in seen:
                queue.append(r)

    print(f"下载 {len(ok)} 个包, 失败 {len(failed)}")
    if failed: print("失败:", failed)

    # 解包到 rootfs
    n = 0
    for pkg, path in ok:
        try:
            with tarfile.open(path) as t:
                for m in t.getmembers():
                    dest = os.path.join(RFS, m.name)
                    # 关键：若目标已存在且是符号链接，必须先删除，
                    # 否则解包会顺着链接写进系统路径（如 /bin/busybox）
                    if os.path.islink(dest):
                        try: os.unlink(dest)
                        except OSError: pass
                    elif os.path.exists(dest) and m.issym():
                        try: os.unlink(dest)
                        except OSError: pass
                t.extractall(RFS, filter="fully_trusted")
            n += 1
        except Exception as e:
            print(f"  解包失败 {pkg}: {e}")
    print(f"解包 {n} 个包到 {RFS}")

if __name__ == "__main__":
    if len(sys.argv) < 2:
        print("用法: addpkgs.py <pkg1> <pkg2> ..."); sys.exit(1)
    main(sys.argv[1:])
