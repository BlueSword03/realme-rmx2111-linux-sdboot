#!/usr/bin/env python3
"""逐核性能测试 —— 识别大小核（适用于同频 SoC）

天玑720 的 8 核都是 2.0 GHz，无法用频率区分大小核。
这个方法用实测性能来识别。

用法: python3 cpu_percore.py
"""
import os, time

def wl(n=1_500_000):
    s = 0
    for i in range(n):
        s += i * i
    return s

def measure(cpu):
    try:
        old = os.sched_getaffinity(0)
        os.sched_setaffinity(0, {cpu})
    except Exception:
        return None
    try:
        wl(300_000)                      # 预热
        best = None
        for _ in range(2):               # 取最好成绩
            t0 = time.perf_counter()
            wl()
            dt = time.perf_counter() - t0
            if best is None or dt < best:
                best = dt
        return best
    finally:
        os.sched_setaffinity(0, old)

n = os.cpu_count() or 1
print(f"=== 逐核性能测试（{n} 核）===\n")

results = {}
for i in range(n):
    d = measure(i)
    results[i] = d
    try:
        with open(f"/sys/devices/system/cpu/cpu{i}/cpufreq/cpuinfo_max_freq") as f:
            khz = int(f.read().strip())
        fs = f"{khz/1e6:.2f} GHz"
    except Exception:
        fs = "?"
    print(f"  CPU{i}  {fs:>10}   {d:.3f} s")

# 按性能分组（快的 = 大核）
times = [d for d in results.values() if d]
if times:
    fastest = min(times)
    slowest = max(times)
    ratio = slowest / fastest if fastest else 1
    print(f"\n  最快 {fastest:.3f} s  /  最慢 {slowest:.3f} s  =  {ratio:.2f}x")

    if ratio > 1.3:
        thr = fastest * 1.3
        big = [c for c, d in results.items() if d and d <= thr]
        small = [c for c, d in results.items() if d and d > thr]
        print(f"\n  大核 (快): CPU {big}")
        print(f"  小核 (慢): CPU {small}")
    else:
        print(f"\n  所有核心性能相近（差异 < 1.3x）")
        print(f"  → 可能是同类型核心，或调度/降频掩盖了差异")

print(f"\n=== 结论 ===")
print(f"  Python 若未绑定核心，调度器可能放到任意核上。")
print(f"  对于同频 SoC，建议先跑此测试确认哪几个是大核。")
