#!/usr/bin/env python3
"""Measure a running Need for Speed Heat session from outside, read-only.

    scripts/measure_session.py [--seconds 120] [--label baseline] [--pid PID]
                               [--wait] [--warmup 90]
    scripts/measure_session.py --compare results/a.json results/b.json

Every second it reads, for the game process:
  * CPU time of every thread (/proc/PID/task/TID/stat, utime + stime) and the
    CPU each thread last ran on, so time on P-cores and E-cores can be told apart
  * the clock of every CPU (cpufreq), the package temperature (coretemp)
  * GPU load, clock, power and temperature (nvidia-smi, if present)

Nothing is written to the game, its folder or its process: /proc and /sys are
only read, and no signal or ptrace is used. The result is printed and saved as
JSON under results/ (beside this repo's scripts/) for --compare.

Threads are grouped by the names the game gives them (Wine passes them on to
Linux, truncated to 15 characters): Job0..Job11 become "Job*", and so on.
"""

import argparse
import json
import os
import re
import subprocess
import sys
import time
from collections import defaultdict

EXE = "NeedForSpeedHeat.exe"
CLK_TCK = os.sysconf("SC_CLK_TCK")
RESULTS = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "results")


def read(path):
    try:
        with open(path, "rb") as f:
            return f.read()
    except OSError:
        return None


def find_game():
    """The pid of NeedForSpeedHeat.exe (the Wine process whose cmdline names it)."""
    found = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        cmd = read(f"/proc/{entry}/cmdline")
        if not cmd:
            continue
        argv0 = cmd.split(b"\0")[0].decode(errors="replace")
        if argv0.replace("\\", "/").split("/")[-1].lower() == EXE.lower():
            found.append(int(entry))
    return found


def cpu_kinds():
    """'P' or 'E' per CPU, from the highest clock each CPU can reach."""
    maxima = {}
    for name in os.listdir("/sys/devices/system/cpu"):
        m = re.fullmatch(r"cpu(\d+)", name)
        if not m:
            continue
        raw = read(f"/sys/devices/system/cpu/{name}/cpufreq/cpuinfo_max_freq")
        if raw:
            maxima[int(m.group(1))] = int(raw)
    if not maxima:
        return {}
    top = max(maxima.values())
    return {cpu: ("P" if khz == top else "E") for cpu, khz in sorted(maxima.items())}


def thread_stats(pid):
    """{tid: (name, ticks, last_cpu)} for every thread of pid."""
    out = {}
    try:
        tids = os.listdir(f"/proc/{pid}/task")
    except OSError:
        return None
    for tid in tids:
        raw = read(f"/proc/{pid}/task/{tid}/stat")
        if not raw:
            continue
        text = raw.decode(errors="replace")
        # comm may contain spaces and parentheses: it ends at the last ')'.
        name = text[text.index("(") + 1:text.rindex(")")]
        fields = text[text.rindex(")") + 2:].split()
        # fields[0] is field 3 (state); utime 14, stime 15, processor 39.
        ticks = int(fields[11]) + int(fields[12])
        last_cpu = int(fields[36])
        out[int(tid)] = (name, ticks, last_cpu)
    return out


def group_of(name):
    m = re.fullmatch(r"(.*?)\d+", name)
    return (m.group(1) + "*") if m and m.group(1) else name


def cpu_clocks():
    clocks = {}
    for name in os.listdir("/sys/devices/system/cpu"):
        m = re.fullmatch(r"cpu(\d+)", name)
        if m:
            raw = read(f"/sys/devices/system/cpu/{name}/cpufreq/scaling_cur_freq")
            if raw:
                clocks[int(m.group(1))] = int(raw) / 1000.0
    return clocks


def package_temp():
    base = "/sys/class/hwmon"
    for h in os.listdir(base):
        if (read(f"{base}/{h}/name") or b"").strip() == b"coretemp":
            for i in range(1, 64):
                label = read(f"{base}/{h}/temp{i}_label")
                value = read(f"{base}/{h}/temp{i}_input")
                if label and label.startswith(b"Package") and value:
                    return int(value) / 1000.0
    return None


class Gpu:
    """nvidia-smi in loop mode, one line per second, read without blocking."""

    def __init__(self):
        self.proc = None
        self.samples = []
        try:
            self.proc = subprocess.Popen(
                ["nvidia-smi", "--query-gpu=utilization.gpu,clocks.gr,power.draw,temperature.gpu",
                 "--format=csv,noheader,nounits", "-lms", "1000"],
                stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
            assert self.proc.stdout is not None
            os.set_blocking(self.proc.stdout.fileno(), False)
        except OSError:
            self.proc = None

    def poll(self):
        if not self.proc or not self.proc.stdout:
            return
        while True:
            line = self.proc.stdout.readline()
            if not line:
                break
            try:
                util, clock, power, temp = (float(v) for v in line.split(","))
                self.samples.append((util, clock, power, temp))
            except ValueError:
                pass

    def stop(self):
        if self.proc:
            self.poll()
            self.proc.terminate()
            self.proc.wait()


def mean(values):
    values = [v for v in values if v is not None]
    return sum(values) / len(values) if values else None


def measure(pid, seconds, label):
    kinds = cpu_kinds()
    gpu = Gpu()
    prev = thread_stats(pid)
    if prev is None:
        sys.exit(f"error: pid {pid} vanished")
    start = time.monotonic()
    names = {tid: v[0] for tid, v in prev.items()}
    per_thread = defaultdict(float)                 # tid -> cores (seconds of CPU)
    per_thread_kind = defaultdict(lambda: defaultdict(float))  # tid -> kind -> seconds
    timeline = []                                   # per second: total cores
    clocks_p, clocks_e, temps = [], [], []
    print(f"measuring pid {pid} for {seconds} s ({len(prev)} threads) ...", file=sys.stderr)
    next_tick = start + 1.0
    while time.monotonic() - start < seconds:
        time.sleep(max(0.0, next_tick - time.monotonic()))
        next_tick += 1.0
        cur = thread_stats(pid)
        if cur is None:
            print("the game exited; stopping early", file=sys.stderr)
            break
        total = 0.0
        for tid, (name, ticks, last_cpu) in cur.items():
            names[tid] = name
            before = prev.get(tid, (name, ticks, last_cpu))[1]
            used = (ticks - before) / CLK_TCK
            if used <= 0:
                continue
            per_thread[tid] += used
            # Last CPU is a point sample; over many seconds it is a fair split.
            per_thread_kind[tid][kinds.get(last_cpu, "?")] += used
            total += used
        timeline.append(total)
        prev = cur
        clocks = cpu_clocks()
        p = [c for cpu, c in clocks.items() if kinds.get(cpu) == "P"]
        e = [c for cpu, c in clocks.items() if kinds.get(cpu) == "E"]
        clocks_p.append(mean(p))
        clocks_e.append(mean(e))
        temps.append(package_temp())
        gpu.poll()
    elapsed = time.monotonic() - start
    gpu.stop()

    groups = defaultdict(lambda: {"cores": 0.0, "threads": 0, "P": 0.0, "E": 0.0})
    threads = []
    for tid, secs in per_thread.items():
        g = groups[group_of(names[tid])]
        g["cores"] += secs / elapsed
        g["threads"] += 1
        g["P"] += per_thread_kind[tid]["P"] / elapsed
        g["E"] += per_thread_kind[tid]["E"] / elapsed
        threads.append({"tid": tid, "name": names[tid], "cores": secs / elapsed})
    threads.sort(key=lambda t: -t["cores"])
    result = {
        "label": label,
        "when": time.strftime("%Y-%m-%d %H:%M:%S"),
        "pid": pid,
        "seconds": round(elapsed, 1),
        "cpu_kinds": kinds,
        "total_cores": sum(per_thread.values()) / elapsed,
        "timeline_cores": [round(v, 2) for v in timeline],
        "groups": dict(sorted(groups.items(), key=lambda kv: -kv[1]["cores"])),
        "threads": threads[:40],
        "clock_p_mhz": mean(clocks_p),
        "clock_e_mhz": mean(clocks_e),
        "package_temp_c": mean(temps),
        "package_temp_max_c": max((t for t in temps if t is not None), default=None),
        "gpu": None,
    }
    if gpu.samples:
        cols = list(zip(*gpu.samples))
        result["gpu"] = {"util_pct": mean(cols[0]), "clock_mhz": mean(cols[1]),
                         "power_w": mean(cols[2]), "temp_c": mean(cols[3])}
    return result


def fmt(v, spec=".2f"):
    return "-" if v is None else format(v, spec)


def report(r):
    print(f"== {r['label']}  ({r['when']}, {r['seconds']} s, pid {r['pid']})")
    print(f"game process total : {fmt(r['total_cores'])} cores busy on average")
    tl = r["timeline_cores"]
    if tl:
        s = sorted(tl)
        print(f"per second         : min {fmt(s[0])}  median {fmt(s[len(s) // 2])}  max {fmt(s[-1])} cores")
    print(f"clocks             : P-cores {fmt(r['clock_p_mhz'], '.0f')} MHz, "
          f"E-cores {fmt(r['clock_e_mhz'], '.0f')} MHz")
    print(f"package temp       : {fmt(r['package_temp_c'], '.1f')} C avg, "
          f"{fmt(r['package_temp_max_c'], '.1f')} C max")
    if r["gpu"]:
        g = r["gpu"]
        print(f"GPU                : {fmt(g['util_pct'], '.0f')}% busy, {fmt(g['clock_mhz'], '.0f')} MHz, "
              f"{fmt(g['power_w'], '.1f')} W, {fmt(g['temp_c'], '.0f')} C")
    print("by thread group    :   cores  threads   on P   on E")
    for name, g in r["groups"].items():
        if g["cores"] < 0.01:
            continue
        print(f"  {name[:16]:16s} : {g['cores']:7.2f}  {g['threads']:7d}  {g['P']:5.2f}  {g['E']:5.2f}")
    print("busiest threads    :")
    for t in r["threads"][:15]:
        print(f"  {t['name'][:16]:16s} tid {t['tid']:<8d} {t['cores']:5.2f} cores")


def compare(a, b):
    print(f"== {a['label']}  ->  {b['label']}")
    rows = [("game total cores", a["total_cores"], b["total_cores"]),
            ("P-core clock MHz", a["clock_p_mhz"], b["clock_p_mhz"]),
            ("E-core clock MHz", a["clock_e_mhz"], b["clock_e_mhz"]),
            ("package temp C", a["package_temp_c"], b["package_temp_c"])]
    if a["gpu"] and b["gpu"]:
        rows += [("GPU busy %", a["gpu"]["util_pct"], b["gpu"]["util_pct"]),
                 ("GPU power W", a["gpu"]["power_w"], b["gpu"]["power_w"])]
    for name in dict.fromkeys(list(a["groups"]) + list(b["groups"])):
        ca = a["groups"].get(name, {}).get("cores", 0.0)
        cb = b["groups"].get(name, {}).get("cores", 0.0)
        if max(ca, cb) >= 0.05:
            rows.append((f"group {name[:16]} cores", ca, cb))
    for name, va, vb in rows:
        delta = "" if va is None or vb is None else f"{vb - va:+.2f}"
        print(f"  {name:28s} {fmt(va):>9s} {fmt(vb):>9s}  {delta}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seconds", type=int, default=120)
    ap.add_argument("--label", default="session")
    ap.add_argument("--pid", type=int, help="measure this process instead of looking for the game")
    ap.add_argument("--compare", nargs=2, metavar=("A.json", "B.json"))
    ap.add_argument("--wait", action="store_true",
                    help="wait for the game to start (up to 30 min) instead of failing")
    ap.add_argument("--warmup", type=int, default=0,
                    help="seconds to let the game run before measuring (loading, menus)")
    args = ap.parse_args()

    if args.compare:
        a, b = (json.load(open(p)) for p in args.compare)
        compare(a, b)
        return
    pid = args.pid
    if pid is None and args.wait:
        print(f"waiting for {EXE} ...", file=sys.stderr)
        deadline = time.monotonic() + 1800
        while not find_game():
            if time.monotonic() > deadline:
                sys.exit(f"error: {EXE} did not start within 30 minutes")
            time.sleep(2)
    if pid is None:
        pids = find_game()
        if not pids:
            sys.exit(f"error: {EXE} is not running")
        if len(pids) > 1:
            sys.exit(f"error: several {EXE} processes {pids}; pass --pid")
        pid = pids[0]
    if args.warmup > 0:
        print(f"found pid {pid}; warming up for {args.warmup} s ...", file=sys.stderr)
        time.sleep(args.warmup)
        if thread_stats(pid) is None:
            sys.exit("error: the game exited during the warm-up")
    r = measure(pid, args.seconds, args.label)
    report(r)
    os.makedirs(RESULTS, exist_ok=True)
    path = os.path.join(RESULTS, f"{time.strftime('%Y%m%d-%H%M%S')}-{re.sub(r'[^A-Za-z0-9_.-]', '_', args.label)}.json")
    with open(path, "w") as f:
        json.dump(r, f, indent=1)
    print(f"saved: {path}")


if __name__ == "__main__":
    main()
