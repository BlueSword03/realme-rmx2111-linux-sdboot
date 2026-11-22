#!/usr/bin/env python3
"""CPU 亲和性对照测试 v2 —— 自动识别并绑定大核

关键改进：
  1. 不依赖频率（天玑720 全核同频，无法用频率区分）
  2. 用实测性能识别大小核
  3. 加大负载，减少固定开销的干扰
  4. 多次测量取中位数，消除抖动

用法: python3 cpu_affinity.py
"""
import os, time, statistics

# 加大 workload，让解释器固定开销占比降低
WORKLOAD_N = 3_000_000

def workload(n=WORKLOAD_N):
    s = 0
    for i in range(n):
        s += i * i
    return s

def measure_on(cpus, rounds=3):
    """绑定到指定核心，返回多次测量中位数"""
    try:
        old = os.sched_getaffinity(0)
        os.sched_setaffinity(0, cpus)
    except Exception as e:
        return None
    try:
        workload(WORKLOAD_N // 5)       # 预热
        times = []
        for _ in range(rounds):
            t0 = time.perf_counter()
            workload()
            times.append(time.perf_counter() - t0)
        return statistics.median(times)
    finally:
        os.sched_setaffinity(0, old)

print("=" * 56)
print("  CPU 大小核识别与性能对照")
print("=" * 56)

n = os.cpu_count() or 1
print(f"\n核心数: {n}")

# ---- 1. 逐核测量 ----
print(f"\n[1] 逐核性能（workload={WORKLOAD_N:,}）")
print("-" * 56)

per_core = {}
for i in range(n):
    d = measure_on({i}, rounds=2)
    per_core[i] = d
    # 读频率作参考
    try:
        with open(f"/sys/devices/system/cpu/cpu{i}/cpufreq/cpuinfo_max_freq") as f:
            khz = int(f.read().strip())
        fs = f"{khz/1e6:.2f} GHz"
    except Exception:
        fs = "?"
    print(f"  CPU{i}   {fs:>10}   {d:6.3f} s")

# ---- 2. 识别大小核 ----
print(f"\n[2] 大小核识别")
print("-" * 56)

valid = {c: d for c, d in per_core.items() if d}
if valid:
    fastest = min(valid.values())
    slowest = max(valid.values())
    ratio = slowest / fastest

    print(f"  最快: {fastest:.3f} s    最慢: {slowest:.3f} s    比值: {ratio:.2f}x")

    if ratio >= 1.25:
        # 用 mid-point 分组，比固定阈值更稳健
        mid = (fastest + slowest) / 2
        big   = sorted([c for c, d in valid.items() if d <= mid])
        small = sorted([c for c, d in valid.items() if d >  mid])
        print(f"  大核: CPU {big}")
        print(f"  小核: CPU {small}")
    else:
        big, small = sorted(valid.keys()), []
        print(f"  所有核心性能相近，视为同质")

    # ---- 3. 大核 vs 全核 ----
    print(f"\n[3] 调度策略对比")
    print("-" * 56)

    t_big = measure_on({big[0]}, rounds=3)
    print(f"  仅大核 CPU{big[0]:<2}        {t_big:6.3f} s")

    if small:
        t_small = measure_on({small[0]}, rounds=3)
        print(f"  仅小核 CPU{small[0]:<2}        {t_small:6.3f} s")
        print(f"  大核/小核加速比     {t_small/t_big:5.2f}x")

    t_all = measure_on(set(range(n)), rounds=3)
    print(f"  不设亲和性        {t_all:6.3f} s")

    if t_all > t_big * 1.10:
        print(f"\n  ⚠️ 未绑定时比绑定大核慢 {(t_all/t_big-1)*100:.0f}%")
        print(f"     → 基准测试必须绑定大核才有意义！")
    else:
        print(f"\n  ✓ 调度器表现良好（差异 <10%）")

print("\n" + "=" * 56)
