#!/usr/bin/env python3
"""Read-only acquisition from the explicitly selected TWRP device.
Requires the SD card already mounted read-only at MOUNT. Does not mount, reboot,
flash or repair anything. Creates a new live-baseline directory, never overwrites.
"""
import datetime
import hashlib
import json
import os
from pathlib import Path
import runpy
import subprocess

ROOT = Path(__file__).resolve().parents[3]
SERIAL = os.environ.get('ADB_SERIAL', '')
MOUNT = os.environ.get('RMX_FREEZE_MOUNT', '/tmp/rmx2111-freeze')
ADB = ['adb', '-s', SERIAL] if SERIAL else ['adb']


def remote(command):
    r = subprocess.run(ADB + ['shell', command], capture_output=True, text=True, check=True)
    return r.stdout.replace('\r\n', '\n')


def sha(path):
    h = hashlib.sha256()
    with path.open('rb') as f:
        for b in iter(lambda: f.read(1024 * 1024), b''):
            h.update(b)
    return h.hexdigest()


def offline():
    mounts = remote('cat /proc/mounts')
    lines = [s.split() for s in mounts.splitlines()]
    sd = [s for s in lines if len(s) >= 4 and s[1] == MOUNT]
    assert len(sd) == 1 and sd[0][0] == '/dev/block/mmcblk0p1'
    assert 'ro' in sd[0][3].split(','), 'SD is not read-only'
    loops = remote('losetup -a')
    assert not loops.strip(), 'Loop devices present: inspect users before acquisition'
    assert remote('getprop ro.twrp.version').strip(), 'Not confirmed TWRP'
    return mounts


def main():
    stamp = datetime.datetime.now(datetime.timezone.utc).strftime('%Y%m%dT%H%M%SZ')
    out = ROOT / 'backup/live-baselines' / stamp
    out.mkdir(parents=True, exist_ok=False)
    (out / 'mounts-before.txt').write_text(offline())
    (out / 'device.txt').write_text(remote('getprop ro.twrp.version; uname -a; cat /proc/cmdline; ls -l /dev/block/by-name/boot /dev/block/by-name/recovery /dev/block/by-name/dtbo'))
    sources = [
        ('boot-current.img', '/dev/block/by-name/boot', 33554432),
        ('recovery-current.img', '/dev/block/by-name/recovery', 134217728),
        ('dtbo-current.img', '/dev/block/by-name/dtbo', 8388608),
        ('alpine-current.ext4', MOUNT + '/alpine.ext4', 536870912),
        ('sd-boot-android.img', MOUNT + '/boot_android.img', 33554432),
        ('sd-boot-sdboot.img', MOUNT + '/boot_sdboot.img', 23144448),
        ('miniinit.log', MOUNT + '/miniinit.log', None),
    ]
    report = {'created_utc': stamp, 'serial': SERIAL, 'status': 'acquiring',
              'artifacts': [], 'scope': 'Exact offline bytes, no on-device writes or restore drill'}
    for name, source, expected_size in sources:
        offline()
        before = remote('sha256sum ' + source).split()[0]
        path = out / name
        with path.open('xb') as f:
            r = subprocess.run(ADB + ['exec-out', 'cat', source], stdout=f, stderr=subprocess.PIPE)
        assert r.returncode == 0, r.stderr.decode(errors='replace')
        after = remote('sha256sum ' + source).split()[0]
        local = sha(path)
        assert before == after == local, f'Changed/incomplete source: {source}'
        assert expected_size is None or path.stat().st_size == expected_size, name
        report['artifacts'].append({'file': name, 'source': source,
                                    'bytes': path.stat().st_size, 'sha256': local,
                                    'device_hash_before_and_after_match': True})
        (out / 'acquisition.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
        print(f'Captured and verified: {name} ({path.stat().st_size} bytes)', flush=True)

    r = subprocess.run(['e2fsck', '-fn', str(out / 'alpine-current.ext4')], capture_output=True, text=True)
    (out / 'e2fsck-alpine.txt').write_text(r.stdout + r.stderr)
    report['e2fsck_readonly_exit_code'] = r.returncode
    (out / 'mounts-after.txt').write_text(offline())
    parser = runpy.run_path(str(ROOT / 'scripts/bootimg.py'))
    report['boot_metadata'] = {}
    sections = {}
    for name in ('boot-current.img', 'recovery-current.img', 'sd-boot-android.img', 'sd-boot-sdboot.img'):
        with (out / name).open('rb') as f:
            h = parser['parse_header'](f)
            offsets = parser['section_offsets'](h)
            meta = {k: h[k] for k in ('header_version', 'page_size', 'kernel_size', 'ramdisk_size', 'dtb_size')}
            meta['sections_sha256'] = {}
            for section in ('kernel', 'ramdisk', 'dtb'):
                f.seek(offsets[section])
                data = f.read(h[section + '_size'])
                assert len(data) == h[section + '_size']
                meta['sections_sha256'][section] = hashlib.sha256(data).hexdigest()
            sections[name] = meta['sections_sha256']
            report['boot_metadata'][name] = meta
    # Full partition may have padding; compare components with the build image.
    with (ROOT / 'tools/sdboot/build/boot_sdboot.img').open('rb') as f:
        h = parser['parse_header'](f)
        offsets = parser['section_offsets'](h)
        local_sections = {}
        for section in ('kernel', 'ramdisk', 'dtb'):
            f.seek(offsets[section])
            local_sections[section] = hashlib.sha256(f.read(h[section + '_size'])).hexdigest()
    report['current_boot_components_match_local_build'] = sections['boot-current.img'] == local_sections
    report['current_recovery_matches_historical_backup'] = sha(out / 'recovery-current.img') == sha(ROOT / 'backup/recovery.img')
    report['current_alpine_matches_local_image'] = sha(out / 'alpine-current.ext4') == sha(ROOT / 'tools/sdboot/out/alpine.ext4')
    report['status'] = 'captured_and_hash_verified'
    report['limitations'] = [
        'No restore/write test performed; recovery adb read access is confirmed, not BROM write recovery.',
        'This is an offline capture, not a fresh Linux boot/function regression test.',
        'Internal DATA/SUPER are not copied; this is not a full-device image.',
        'Current source is not certified reproducibly identical to captured init binary.',
        'Independent physical-disk copy remains a user follow-up.']
    (out / 'acquisition.json').write_text(json.dumps(report, ensure_ascii=False, indent=2) + '\n')
    (out / 'README.md').write_text('''# RMX2111 实机离线基线

通过指定序列号的 TWRP adb 只读导出。SD 卡已只读挂载、无 loop 使用；
每个来源在导出前后各计算一次 SHA-256，并与本地文件核对。

- boot-current.img：当前 boot 分区原始字节（含分区尾部）。
- recovery-current.img / dtbo-current.img：当前恢复与覆盖设备树分区。
- alpine-current.ext4：包含实机 SD 镜像中的软件与配置；文件系统检查不进行修复。
- sd-boot-*.img：SD 上既有候选镜像，可能比当前 boot 旧，不能混用名称。
- acquisition.json：身份、组件哈希、大小、文件系统检查与比较结果。
- SHA256SUMS：在本目录执行 sha256sum -c SHA256SUMS。

原始出厂/参考 boot 与校准数据请同时保留在较早的本地固化快照中。
本目录不是全盘备份，也没有执行恢复演练；不要把“成功读出”当成“已验证写回”。
本轮没有刷写、重启或修复手机文件系统。TWRP 可能自行挂载 DATA/cache，
“只读”指本轮采集路径，不表示 recovery 的所有后台行为完全无写入。

备份含设备标识及 rootfs 中可能的凭据，仅供本地保存，不公开上传。
''')
    files = sorted(p for p in out.rglob('*') if p.is_file())
    (out / 'SHA256SUMS').write_text(''.join(f'{sha(p)}  {p.name}\n' for p in files))
    print(f'OUTPUT={out.relative_to(ROOT)}', flush=True)
    print(json.dumps({k: report[k] for k in ('e2fsck_readonly_exit_code', 'current_boot_components_match_local_build', 'current_alpine_matches_local_image', 'current_recovery_matches_historical_backup')}, ensure_ascii=False), flush=True)
    assert r.returncode == 0, 'Filesystem check found issues: preserve capture; inspect log, do not repair automatically'


if __name__ == '__main__':
    main()
