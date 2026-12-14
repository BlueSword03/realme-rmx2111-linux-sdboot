#!/usr/bin/env python3
"""Freeze local RMX2111 artifacts without rebuilding, flashing or modifying inputs.
Run from any directory. Creates a new backup/baselines/<timestamp>/ directory.
The snapshot is local evidence, NOT proof that these exact bytes ran on-device.
"""
import datetime
import gzip
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess
import tarfile

ROOT = Path(__file__).resolve().parents[3]


def digest(p):
    h = hashlib.sha256()
    with p.open('rb') as f:
        for block in iter(lambda: f.read(1024 * 1024), b''):
            h.update(block)
    return h.hexdigest()


def boot(p):
    d = p.read_bytes()
    assert d[:8] == b'ANDROID!', str(p)
    ks, ka, rs, ra, ss, sa, tags, pg, hv, osv = struct.unpack_from('<10I', d, 8)
    assert hv == 2 and pg == 2048, (hv, pg)
    align = lambda n: (n + pg - 1) // pg * pg
    ro = align(pg + ks)
    so = align(ro + rs)
    rds = struct.unpack_from('<I', d, 1632)[0]
    do = align(align(so + ss) + rds)
    ds = struct.unpack_from('<I', d, 1648)[0]
    assert ds > 0 and do + ds <= len(d)
    return {'header_version': hv, 'page_size': pg, 'kernel_size': ks,
            'ramdisk_size': rs, 'dtb_size': ds,
            'kernel_addr': hex(ka), 'ramdisk_addr': hex(ra)}, {
                'kernel': d[pg:pg+ks], 'ramdisk': d[ro:ro+rs], 'dtb': d[do:do+ds]}


def cpio_init(blob):
    d = gzip.decompress(blob)
    i = 0
    while i + 110 <= len(d):
        assert d[i:i+6] in (b'070701', b'070702'), 'invalid newc'
        fields = [int(d[i+6+j*8:i+14+j*8], 16) for j in range(13)]
        size, namesz = fields[6], fields[11]
        name = d[i+110:i+110+namesz-1].decode()
        start = (i+110+namesz+3) & ~3
        assert start + size <= len(d)
        if name.lstrip('./') == 'init':
            return d[start:start+size]
        if name == 'TRAILER!!!':
            break
        i = (start+size+3) & ~3
    raise ValueError('no init in ramdisk')


def main():
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    out = ROOT / 'backup' / 'baselines' / stamp
    out.mkdir(parents=True, exist_ok=False)
    records = []
    # Fresh files only, never hard links: later edits cannot alter this copy.
    inputs = sorted((ROOT / 'backup/critical').glob('*.img'))
    inputs += [ROOT / p for p in (
        'backup/critical_sha256.txt', 'backup/preloader_sha256.txt',
        'backup/sda_preloader.img', 'backup/sdb_preloader_b.img',
        'backup/recovery.img', 'backup/twrp_recovery.img',
        'backup/working/boot_sdboot_v1.img', 'backup/working/alpine_v1_python.ext4',
        'tools/sdboot/build/boot_sdboot.img', 'tools/sdboot/build/init',
        'tools/sdboot/build/ramdisk.cpio.gz', 'tools/sdboot/out/alpine.ext4',
        'tools/sdboot/out/rootfs.ext4')]
    for src in inputs:
        assert src.is_file() and not src.is_symlink(), str(src)
        before = src.stat()
        rel = src.relative_to(ROOT)
        dst = out / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        sha = digest(src)
        assert digest(dst) == sha, str(src)
        after = src.stat()
        assert (before.st_size, before.st_mtime_ns) == (after.st_size, after.st_mtime_ns)
        records.append({'path': str(rel), 'size': after.st_size, 'sha256': sha})

    checks = {}
    for name in ('critical_sha256.txt', 'preloader_sha256.txt'):
        for line in (out / 'backup' / name).read_text().splitlines():
            sha, rel = line.split(maxsplit=1)
            assert digest(out / 'backup' / rel.strip().lstrip('*')) == sha, rel
    checks['original_backup_manifests_match'] = True

    _, stock = boot(out / 'backup/critical/boot.img')
    checks['boot_images'] = {}
    for rel in ('tools/sdboot/build/boot_sdboot.img', 'backup/working/boot_sdboot_v1.img'):
        meta, parts = boot(out / rel)
        meta['kernel_matches_reference'] = parts['kernel'] == stock['kernel']
        meta['dtb_matches_reference'] = parts['dtb'] == stock['dtb']
        assert meta['kernel_matches_reference'] and meta['dtb_matches_reference']
        meta['sections_sha256'] = {k: hashlib.sha256(v).hexdigest() for k, v in parts.items()}
        checks['boot_images'][rel] = meta
        if rel.startswith('tools/'):
            assert parts['ramdisk'] == (out / 'tools/sdboot/build/ramdisk.cpio.gz').read_bytes()
            assert cpio_init(parts['ramdisk']) == (out / 'tools/sdboot/build/init').read_bytes()
    checks['ramdisk_and_embedded_init_match_build_files'] = True

    # Read-only fsck. Never use -y or alter the source/snapshot filesystem.
    for rel in ('tools/sdboot/out/alpine.ext4', 'tools/sdboot/out/rootfs.ext4',
                'backup/working/alpine_v1_python.ext4'):
        r = subprocess.run(['e2fsck', '-fn', str(out / rel)], capture_output=True, text=True)
        log = out / ('e2fsck-' + Path(rel).name + ('-working' if 'working' in rel else '') + '.txt')
        log.write_text(r.stdout + r.stderr)
        checks['fsck:' + rel] = r.returncode
        assert r.returncode == 0, f'fsck failed: {rel}, see {log}'

    # Archive source/docs/evidence, not extracted rootfs trees or mount points.
    selected = set()
    for base, pattern in [('tools/sdboot', '*.sh'), ('tools/sdboot', '*.py'),
                          ('tools/sdboot', '*.c'), ('tools/sdboot/bench', '*.py'),
                          ('tools/touch', '*.c')]:
        selected.update((ROOT / base).glob(pattern))
    for base in ('docs/调研', 'logs/capture_20261117'):
        selected.update(p for p in (ROOT / base).rglob('*') if p.is_file() and not p.is_symlink())
    selected.update(ROOT / p for p in ('scripts/bootimg.py', 'scripts/dtb2dts.py',
                                      'port/kernel_sanba/kernel.config'))
    source_records = []
    with tarfile.open(out / 'source-docs-evidence.tar.gz', 'w:gz', dereference=False) as tar:
        for p in sorted(selected):
            assert not p.is_symlink()
            rel = str(p.relative_to(ROOT))
            data = p.read_bytes()
            source_records.append({'path': rel, 'sha256': hashlib.sha256(data).hexdigest()})
            # Use the same captured bytes for the archive and manifest.
            import io
            info = tar.gettarinfo(str(p), arcname=rel)
            info.size = len(data)
            tar.addfile(info, io.BytesIO(data))
    with tarfile.open(out / 'source-docs-evidence.tar.gz', 'r:gz') as tar:
        for item in source_records:
            assert hashlib.sha256(tar.extractfile(item['path']).read()).hexdigest() == item['sha256']

    report = {'created_utc': stamp, 'workspace': str(ROOT), 'artifacts': records,
              'source_files': source_records, 'checks': checks,
              'limitations': [
                  'Local snapshot only; no device queried, flashed, rebooted or modified.',
                  'Current init.c is newer than the boot build; source/binary correspondence is NOT certified.',
                  'Historical working v1 is preserved separately, not re-tested this session.',
                  'Phone SD image and installed package changes are NOT captured from the live device.',
                  'Recovery files are preserved as evidence; size/target compatibility is NOT certified.',
                  'Same physical host disk, NOT an offsite/disaster-recovery backup.',
                  'No reproducible rebuild or BROM restore drill was performed.']}
    (out / 'verification.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
    (out / 'README.md').write_text('''# RMX2111 本地主线适配前快照

本目录由 freeze_baseline.py 生成，不覆盖源文件，也不执行刷写。

- `backup/working/`：先前留存的历史可用版本；本轮未重新实机验收。
- `tools/sdboot/`：当前本地产物；不能按文件名或时间断言与手机相同。
- `backup/critical/`：关键分区备份，已对照原始哈希。
- `source-docs-evidence.tar.gz`：当前脚本、文档、4.14 配置、运行时硬件采集。
- `verification.json`：检查结果及明确限制。
- `SHA256SUMS`：从本目录运行 `sha256sum -c SHA256SUMS`。

注意：当前 init.c 比 boot 构建更新，不能宣称源码与二进制完全对应。
手机 SD 上后续 apk 安装的变化尚未离线拉回。若需精确“实机金样”，应在
用户确认的 TWRP 环境中先卸载 ext4/loop、sync，再只读拉取 boot 与 SD 镜像。
不要直接复制正在被读写的 rootfs 镜像。

已有 recovery 文件仅保存，未验证分区适配性；禁止仅凭文件名直接刷入。
本目录含设备专属校准信息，不应公开上传；请另存一份到独立介质。

回滚参考（仅列命令，本轮未执行）：
```sh
sha256sum -c SHA256SUMS
fastboot flash boot backup/critical/boot.img
# 仅在刷写明确成功后：fastboot reboot
```
这只恢复 boot，不是整机自动救砖流程；必须核对设备身份与当前固件配套。
''')
    files = sorted(p for p in out.rglob('*') if p.is_file())
    sums = ''.join(f'{digest(p)}  {p.relative_to(out)}\n' for p in files)
    (out / 'SHA256SUMS').write_text(sums)
    print(out.relative_to(ROOT))
    print(f'Copied {len(records)} artifacts; archived {len(source_records)} source/evidence files.')
    print('All assertions and read-only filesystem checks passed.')


if __name__ == '__main__':
    main()
