#!/usr/bin/env python3
# ============================================================================
# 在**无 chroot / 无 root**的宿主机上重建 debian_rootfs（等效于 mke2fs -d 能直接
# 使用的 “干净” rootfs），供 `bash sdboot/mkdebian.sh --overlay --image` 使用。
#
# 为什么需要它
# ------------
# `mke2fs -d <dir>` 的 libext2fs populate_fs2 遇到 **硬链接**（st_nlink > 1 且
# 已不是“目录 .”/“目录 ..”）、**设备节点**或**管道**时直接报
# `populate_fs2: 没有那个文件或目录 调用 stat 时` 并中止；此时镜像只写了一半，
# 但脚本会继续 `e2fsck -y` + `gzip`，产出一个**残缺却看起来正常**的 debian.ext4。
#
# 历史上出现过两次：
#   1. 2026-12-10 的 v1 版本 = debootstrap --foreign + 仅极少数自定义文件
#      （rmx-localed / phosh.mo 等大量文件缺失，init 仍是旧版）；
#   2. 2026-12-13 22:49 某次 --overlay 之后 debian_rootfs 被“原样拷贝”，
#      /dev 下全是 0 字节普通文件，且 /usr/bin/perl 与 perl5.36.0 成为硬链接，
#      正是上面 mke2fs 会拒绝的状态。
#
# 本脚本做的事（全程 fakeroot 串行、不需要 root）
# ----------------------------------------------
#   1. 读取当前 debian_rootfs/debootstrap/debpaths，校验每个 .deb 仍在
#      var/cache/apt/archives/ 下。
#   2. `dpkg --unpack` 全部 base 包到**临时 rootfs**，重建 /var/lib/dpkg/info 等
#      真实解包状态（原 rootfs 的 /var/lib/dpkg/info 为空，说明 depackage 从未完成）。
#   3. 用当前（有缺口的）rootfs 做“补丁层”盖到临时 rootfs 上（删除过时文件、覆盖
#      改动过的文件），保留 debootstrap 的 first-boot 标记（/debootstrap）。
#   4. 硬件节点从 /dev 移除（由内核 devtmpfs 提供），恢复标准 /dev 目录结构；
#      hardlink 恢复成独立 inode（mke2fs 硬性要求）。
#   5. 原子替换 sdboot/out/debian_rootfs，并给出路径清单供 mkdebian.sh --overlay
#      重新注入 debian_src/ + 图形栈。
#
# 用法：
#   fakeroot-tcp -- python3 sdboot/tools/rebuild-debian-rootfs.py [--force]
# ============================================================================
import argparse
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SDDIR = os.path.join(REPO, "sdboot")
OLD = os.path.join(SDDIR, "out", "debian_rootfs")
TMP = os.path.join(SDDIR, "out", ".debian_rootfs.rebuild")
BAK = os.path.join(SDDIR, "out", ".debian_rootfs.bak")
# debootstrap 自身生成、与包内容无关的标记目录
DEBOOTSTRAP_MARKERS = {"debootstrap"}


def say(msg):
    print("\033[1;34m==> %s\033[0m" % msg, flush=True)


def ok(msg):
    print("  \033[32m✓\033[0m %s" % msg, flush=True)


def die(msg):
    print("  \033[31m✗ %s\033[0m" % msg, file=sys.stderr, flush=True)
    sys.exit(1)


def run(cmd, **kw):
    print("    $ " + " ".join(cmd), flush=True)
    r = subprocess.run(cmd, **kw)
    if r.returncode != 0:
        die("命令失败 (rc=%d): %s" % (r.returncode, " ".join(cmd)))


def load_debpaths(rootfs):
    path = os.path.join(rootfs, "debootstrap", "debpaths")
    if not os.path.isfile(path):
        die("缺少 %s（请先 debootstrap --foreign）" % path)
    debs = []
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line:
            continue
        pkg, rel = line.split(None, 1)
        full = os.path.join(rootfs, rel.lstrip("/"))
        if not (os.path.isfile(full) and os.path.getsize(full) > 0):
            die("缺少缓存包 %s（%s）" % (rel, pkg))
        debs.append(full)
    if not debs:
        die("debpaths 为空")
    return debs


def unpack_base(rootfs, debs):
    env = dict(os.environ)
    env.update({
        "DEBIAN_FRONTEND": "noninteractive",
        "DEBCONF_NONINTERACTIVE_SEEN": "true",
        # 让 dpkg 的 maintainer 脚本在 host 上跑不起来时也不至于中断；
        # base 包的 preinst 多为 shell 判断，fakeroot 下可执行。
        "DPKG_FORCE": "depends,confdef,confold,overwrite",
    })
    cmd = [
        "dpkg", "--force-depends", "--force-confdef", "--force-confold",
        "--force-overwrite", "--force-not-root", "--root=" + rootfs,
        "--log=" + os.path.join(rootfs, "var/log/dpkg-unpack.log"),
        "--force-script-chrootless", "--no-triggers", "--unpack",
    ] + debs
    run(cmd, env=env)


def apply_layer(old, new):
    """把 old（当前 rootfs）作为补丁层叠加到 new（刚解包的基础系统）上。"""
    removed = 0
    for dirpath, dirnames, filenames in os.walk(old):
        rel = os.path.relpath(dirpath, old)
        top = rel.split(os.sep)[0]
        if top == "debootstrap":
            continue
        if rel == "dev":
            # /dev 由内核 devtmpfs 提供，只恢复目录结构，不拷贝任何文件
            fix_dev(new)
            dirnames[:] = []
            continue
        tgt_dir = os.path.normpath(os.path.join(new, rel))
        for d in list(dirnames):
            src = os.path.join(dirpath, d)
            dst = os.path.join(tgt_dir, d)
            if os.path.islink(src):
                # 目录位置的符号链接（/bin -> usr/bin 之类）
                if os.path.lexists(dst) and (not os.path.isdir(dst) or os.path.islink(dst)):
                    os.unlink(dst)
                if not os.path.lexists(dst):
                    os.symlink(os.readlink(src), dst)
                continue
            if not os.path.isdir(dst):
                if os.path.lexists(dst):
                    os.unlink(dst)
                os.makedirs(dst, exist_ok=True)
                shutil.copystat(src, dst)
        for f in filenames:
            src = os.path.join(dirpath, f)
            dst = os.path.join(tgt_dir, f)
            os.makedirs(tgt_dir, exist_ok=True)
            if os.path.lexists(dst):
                try:
                    st_src, st_dst = os.lstat(src), os.lstat(dst)
                except FileNotFoundError:
                    st_src = st_dst = None
                same_kind = st_src and st_dst and ((os.path.islink(src) and os.path.islink(dst)) or
                                                   (os.path.isfile(src) and os.path.isfile(dst)))
                if not same_kind:
                    if os.path.isdir(dst) and not os.path.islink(dst):
                        shutil.rmtree(dst)
                    else:
                        os.unlink(dst)
                elif not os.path.islink(src):
                    os.unlink(dst)
            if os.path.islink(src):
                os.symlink(os.readlink(src), dst)
            else:
                # copyfile 而非 copy2：copy2 可能重建硬链接语义之外的一切，这里要独立 inode
                shutil.copyfile(src, dst, follow_symlinks=False)
                shutil.copymode(src, dst)
    # 删除 old 中存在、new 中已不存在的文件（避免 dpkg 已移除的包残留）
    for dirpath, dirnames, filenames in os.walk(new, topdown=False):
        rel = os.path.relpath(dirpath, new)
        top = rel.split(os.sep)[0]
        if top in DEBOOTSTRAP_MARKERS or top == "debootstrap":
            continue
        for f in filenames + dirnames:
            p = os.path.join(dirpath, f)
            relp = os.path.relpath(p, new)
            if relp.split(os.sep)[0] == "debootstrap":
                continue
            if not os.path.lexists(os.path.join(old, relp)):
                if os.path.isdir(p) and not os.path.islink(p):
                    if not os.listdir(p):
                        os.rmdir(p)
                else:
                    os.unlink(p)
                    removed += 1
    return removed


def fix_dev(rootfs):
    dev = os.path.join(rootfs, "dev")
    for entry in os.listdir(dev):
        p = os.path.join(dev, entry)
        if not os.path.islink(p) and not os.path.isdir(p):
            os.unlink(p)
    for d in ("pts", "shm"):
        d = os.path.join(dev, d)
        if os.path.isdir(d) and not os.path.islink(d):
            shutil.rmtree(d)
        os.makedirs(d, exist_ok=True)
    tmp = os.path.join(dev, "tmp")
    os.makedirs(tmp, exist_ok=True)
    try:
        os.chmod(tmp, 0o1777)
    except OSError:
        pass
    for name, target in (("fd", "/proc/self/fd"), ("stdin", "/proc/self/fd/0"),
                         ("stdout", "/proc/self/fd/1"), ("stderr", "/proc/self/fd/2")):
        p = os.path.join(dev, name)
        if os.path.lexists(p):
            os.unlink(p)
        os.symlink(target, p)


def break_hardlinks(rootfs):
    seen = {}
    fixed = 0
    for dirpath, dirnames, filenames in os.walk(rootfs):
        for f in filenames:
            p = os.path.join(dirpath, f)
            try:
                st = os.lstat(p)
            except FileNotFoundError:
                continue
            if not os.path.isfile(p) or os.path.islink(p) or st.st_nlink <= 2:
                continue
            key = (st.st_dev, st.st_ino)
            if key in seen:
                shutil.copyfile(p, p + ".hl-tmp")
                os.chmod(p + ".hl-tmp", st.st_mode & 0o7777)
                os.utime(p + ".hl-tmp", ns=(st.st_atime_ns, st.st_mtime_ns))
                os.replace(p + ".hl-tmp", p)
                fixed += 1
            else:
                seen[key] = p
    return fixed


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force", action="store_true", help="即使已有重建产物也重新执行")
    args = ap.parse_args()

    if not os.path.isdir(OLD):
        die("缺少 %s" % OLD)
    if os.geteuid() == 0 and "FAKEROOTKEY" not in os.environ:
        die("请在 fakeroot 下运行（fakeroot-tcp -- python3 %s）" % os.path.relpath(__file__))
    if os.path.exists(TMP):
        if not args.force:
            die("%s 已存在（--force 重新执行）" % TMP)
        shutil.rmtree(TMP)

    say("1. 校验 debootstrap 缓存包")
    debs = load_debpaths(OLD)
    ok("%d 个 .deb 齐全" % len(debs))

    say("2. dpkg --unpack 基础系统到临时 rootfs")
    os.makedirs(TMP)
    for sub in ("bin", "sbin", "lib", "usr", "etc", "var/lib/dpkg/info", "var/cache/apt/archives",
                "var/log", "var/lib/apt/lists/partial", "var/lib/apt/lists/auxfiles",
                "proc", "sys", "run", "tmp", "root", "mnt", "media", "opt", "srv", "home"):
        os.makedirs(os.path.join(TMP, sub), exist_ok=True)
    os.chmod(os.path.join(TMP, "tmp"), 0o1777)
    os.makedirs(os.path.join(TMP, "debootstrap"), exist_ok=True)
    arch = open(os.path.join(OLD, "debootstrap", "arch"), encoding="utf-8").read().strip()
    open(os.path.join(TMP, "debootstrap", "arch"), "w").write(arch + "\n")
    unpack_base(TMP, debs)
    ok("dpkg --unpack 完成（%d 个包）" % len(debs))

    say("3. 叠加当前 rootfs 补丁层")
    removed = apply_layer(OLD, TMP)
    ok("叠加完成，清理了 %d 个不应存在的文件" % removed)

    say("4. 规范化 /dev 与硬链接")
    fix_dev(TMP)
    hl = break_hardlinks(TMP)
    ok("硬链接解复 %d 个；/dev 已恢复为目录结构（内核 devtmpfs 挂载点）" % hl)

    say("5. 原子替换 debian_rootfs")
    if os.path.exists(BAK):
        shutil.rmtree(BAK)
    os.rename(OLD, BAK)
    os.rename(TMP, OLD)
    ok("新 rootfs: %s（旧版备份: %s）" % (OLD, BAK))
    print("\n下一步：bash sdboot/mkdebian.sh --overlay && bash sdboot/mkdebian.sh --image\n")
    print("STAGE1_READY=1")


if __name__ == "__main__":
    main()
