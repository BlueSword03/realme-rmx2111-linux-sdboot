#!/usr/bin/env python3
"""RMX2111 (MT6853/天玑720) Linux 基准测试

用法: python3 bench.py
"""
import os, sys, time, platform, hashlib, json

def hdr(t):
    print(f"\n{'='*50}\n  {t}\n{'='*50}")

def bench(name, fn, unit=""):
    t0 = time.perf_counter()
    r = fn()
    dt = time.perf_counter() - t0
    print(f"  {name:<28} {dt:8.3f} s  {unit}")
    return dt

hdr("系统信息")
print(f"  Python      : {sys.version.split()[0]}")
print(f"  平台        : {platform.machine()}")
print(f"  内核        : {platform.release()}")
print(f"  CPU 核心    : {os.cpu_count()}")

try:
    with open("/proc/cpuinfo") as f:
        for line in f:
            if line.startswith("BogoMIPS"):
                print(f"  BogoMIPS    : {line.split(':')[1].strip()}"); break
except Exception: pass

try:
    mi = {}
    with open("/proc/meminfo") as f:
        for line in f:
            k, v = line.split(":", 1)
            mi[k] = v.strip()
    print(f"  内存总量    : {mi.get('MemTotal','?')}")
    print(f"  内存可用    : {mi.get('MemAvailable','?')}")
except Exception: pass

# ---------- CPU 拓扑与亲和性 ----------
def _quick_probe(cpu):
    """在单核上跑一小段，用于识别大小核"""
    try:
        old = os.sched_getaffinity(0)
        os.sched_setaffinity(0, {cpu})
    except Exception:
        return None
    try:
        wl = lambda n: sum(i * i for i in range(n))
        wl(200_000)                      # 预热
        t0 = time.perf_counter()
        wl(800_000)
        return time.perf_counter() - t0
    except Exception:
        return None
    finally:
        os.sched_setaffinity(0, old)

try:
    ncpu = os.cpu_count() or 1

    # 先读频率（仅作展示）
    freq = {}
    for i in range(ncpu):
        try:
            with open(f"/sys/devices/system/cpu/cpu{i}/cpufreq/cpuinfo_max_freq") as f:
                freq[i] = int(f.read().strip())
        except Exception:
            freq[i] = 0

    uniq_freq = set(v for v in freq.values() if v)
    print(f"\n  CPU 核心: {ncpu}")

    if len(uniq_freq) > 1:
        # 频率不同 → 直接按频率分簇（快）
        clusters = {}
        for i, k in freq.items():
            clusters.setdefault(k, []).append(i)
        print(f"  CPU 簇（按频率）:")
        for k in sorted(clusters, reverse=True):
            print(f"    CPU{min(clusters[k])}-{max(clusters[k])}  {k/1e6:.2f} GHz")
        big_cpus = clusters[max(clusters)]
        print(f"  → 绑定到最大频率簇 CPU{big_cpus[0]}")
    else:
        # 同频 → 必须用实测性能识别（天玑720 属于这种情况！）
        print(f"  ⚠️ 所有核心同频 ({max(uniq_freq)/1e6:.2f} GHz)"
              if uniq_freq else "  ⚠️ 无法读取频率")
        print(f"  → 用实测性能识别大小核（约需 3 秒）")

        probe = {}
        for i in range(ncpu):
            d = _quick_probe(i)
            if d:
                probe[i] = d

        if probe:
            fastest = min(probe.values())
            # 快 25% 以上视为大核
            big_cpus = sorted([c for c, d in probe.items()
                               if d <= fastest * 1.25])
            if len(big_cpus) == ncpu:
                print(f"  → 所有核心性能相近，视为同质")
            else:
                small_cnt = ncpu - len(big_cpus)
                print(f"  → 识别出大核: CPU {big_cpus}  （小核 {small_cnt} 个）")

    # 绑定到大核
    try:
        os.sched_setaffinity(0, {big_cpus[0]})
        print(f"  ✅ 已绑定到 CPU{big_cpus[0]}")
    except Exception as e:
        print(f"  ⚠️ 绑定失败: {e}")

except Exception as e:
    print(f"\n  CPU 拓扑处理失败: {e}")

# ---------- CPU 整数 ----------
hdr("CPU 整数运算")
bench("10^7 次循环求和", lambda: sum(i for i in range(10_000_000)))
bench("10^6 次平方和", lambda: sum(i*i for i in range(1_000_000)))
bench("fib(25) 递归", lambda: (lambda f: (f(f,25),)[0])(lambda s,n: n if n<2 else s(s,n-1)+s(s,n-2)))

# ---------- 浮点 ----------
hdr("浮点运算")
def float_loop():
    s = 0.0
    for i in range(1_000_000):
        s += (i ** 0.5) / (i + 1)
    return s
bench("10^6 次 sqrt+div", float_loop)

def math_sum():
    import math
    return sum(math.sin(i/1000) for i in range(500_000))
bench("5×10^5 次 sin()", math_sum)

# ---------- 内存 ----------
hdr("内存带宽")
def mem_alloc():
    d = bytearray(64 * 1024 * 1024)     # 64 MB
    for i in range(0, len(d), 4096):
        d[i] = i & 0xFF
    return len(d)
bench("分配+触碰 64MB", mem_alloc)

def mem_copy():
    src = bytearray(32 * 1024 * 1024)
    dst = bytearray(len(src))
    dst[:] = src
    return len(dst)
bench("拷贝 32MB", mem_copy)

# ---------- 加密 ----------
hdr("哈希/加密")
data = b"x" * (8 * 1024 * 1024)   # 8 MB
bench("SHA256 8MB", lambda: hashlib.sha256(data).hexdigest()[:16])
bench("MD5 8MB", lambda: hashlib.md5(data).hexdigest()[:16])

# ---------- 磁盘 ----------
hdr("磁盘 I/O")

# 检测 /tmp 是什么文件系统 —— 若是 tmpfs，测的是内存不是磁盘
def fstype_of(path):
    try:
        best = ""
        best_len = -1
        with open("/proc/mounts") as f:
            for line in f:
                parts = line.split()
                if len(parts) < 3: continue
                mp, fs = parts[1], parts[2]
                if path == mp or path.startswith(mp.rstrip("/") + "/"):
                    if len(mp) > best_len:
                        best, best_len = fs, len(mp)
        return best or "unknown"
    except Exception:
        return "unknown"

tmp_fs = fstype_of("/tmp")
print(f"  /tmp 文件系统  : {tmp_fs}" +
      ("   ⚠️ tmpfs = 内存盘，非真实磁盘!" if tmp_fs == "tmpfs" else ""))

# 选一个真实磁盘路径做 I/O 测试
cands = ["/root", "/var/tmp", "/tmp"]
io_dir = None
for c in cands:
    if os.path.isdir(c) and os.access(c, os.W_OK):
        if fstype_of(c) != "tmpfs":
            io_dir = c; break
if io_dir is None:
    io_dir = "/root" if os.path.isdir("/root") else "/tmp"
print(f"  I/O 测试路径   : {io_dir} ({fstype_of(io_dir)})")
def disk_write():
    p = os.path.join(io_dir, "bench_io.bin")
    buf = b"Z" * (1024 * 1024)     # 1 MB
    with open(p, "wb") as f:
        for _ in range(32):         # 32 MB
            f.write(buf)
        f.flush(); os.fsync(f.fileno())
    sz = os.path.getsize(p)
    os.unlink(p)
    return sz
bench("写入 32MB (fsync)", disk_write)

def disk_read():
    p = os.path.join(io_dir, "bench_io2.bin")
    buf = b"Q" * (1024 * 1024)
    with open(p, "wb") as f:
        for _ in range(32): f.write(buf)
        f.flush(); os.fsync(f.fileno())
    t0 = time.perf_counter()
    with open(p, "rb") as f:
        while f.read(1024*1024): pass
    dt = time.perf_counter() - t0
    os.unlink(p)
    return dt
bench("读取 32MB", disk_read)

# ---------- JSON ----------
hdr("数据序列化")
obj = {"items": [{"id": i, "name": f"item{i}", "val": i*1.5} for i in range(20000)]}
bench("JSON 序列化 20k 条", lambda: len(json.dumps(obj)))
s = json.dumps(obj)
bench("JSON 反序列化 20k 条", lambda: len(json.loads(s)))

hdr("完成")
print("  所有测试执行完毕")
