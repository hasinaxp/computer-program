#!/usr/bin/env python3
"""benchmarks cpc against gcc on the equivalent programs in bench/ and writes
report/bench_result.md.

    python3 scripts/run_benchmark.py                   every bench/<name>.cp with a bench/<name>.c
    python3 scripts/run_benchmark.py nbody vm          only these
    python3 scripts/run_benchmark.py --runs 3 --cpc-flags=-O0 --gcc O2,O3

each binary is run --runs times: the best and median wall time, user + sys cpu
of the best run and peak memory (max rss) are recorded. every binary must print
exactly what gcc -O2's does, or the run stops.
"""
import argparse, datetime, math, os, platform, re, shlex, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BENCH = os.path.join(ROOT, "bench")
OUT = os.path.join(ROOT, "build", "bench")


def sh(cmd, **kw):
    return subprocess.run(cmd, cwd=ROOT, check=True, capture_output=True, text=True, **kw)


def timed_build(cmd):
    t0 = time.perf_counter()
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"build failed: {' '.join(cmd)}\n{r.stdout}{r.stderr}")
    return time.perf_counter() - t0


def run_once(exe):
    """(wall s, user + sys s, max rss KiB, stdout)"""
    t0 = time.perf_counter()
    p = subprocess.Popen([exe], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    out = p.stdout.read()
    err = p.stderr.read()
    _, status, ru = os.wait4(p.pid, 0)
    wall = time.perf_counter() - t0
    p.returncode = 0  # reaped by wait4: keep Popen from waiting again
    code = os.WEXITSTATUS(status) if os.WIFEXITED(status) else 128 + os.WTERMSIG(status)
    if code != 0:
        sys.exit(f"{exe} exited with {code}\n{err.decode(errors='replace')}")
    return wall, ru.ru_utime + ru.ru_stime, ru.ru_maxrss, out.decode(errors="replace")


def measure(exe, runs):
    walls, best = [], None
    for _ in range(runs):
        r = run_once(exe)
        walls.append(r[0])
        if best is None or r[0] < best[0]:
            best = r
    walls.sort()
    return {"best": best[0], "median": walls[len(walls) // 2], "cpu": best[1], "rss": best[2], "out": best[3]}


def describe(name):
    """the first // comment line of bench/<name>.cp"""
    with open(os.path.join(BENCH, name + ".cp")) as f:
        for line in f:
            line = line.strip()
            if line.startswith("//"):
                return line[2:].strip()
            if line:
                break
    return ""


def machine():
    cpu = platform.processor() or platform.machine()
    try:
        with open("/proc/cpuinfo") as f:
            m = re.search(r"model name\s*:\s*(.*)", f.read())
            if m:
                cpu = m.group(1).strip()
    except OSError:
        pass
    return cpu, os.cpu_count(), platform.platform()


def geomean(xs):
    xs = [x for x in xs if x > 0]
    return math.exp(sum(math.log(x) for x in xs) / len(xs)) if xs else 0.0


def fmt_s(x):
    return f"{x:.3f}"


def fmt_kib(k):
    return f"{k / 1024:.1f} MiB" if k >= 1024 else f"{k} KiB"


def fmt_bytes(n):
    return f"{n / 1024:.0f} KiB" if n >= 1024 else f"{n} B"


def main():
    ap = argparse.ArgumentParser(description="benchmark cpc against gcc")
    ap.add_argument("names", nargs="*", help="benchmarks (default: all pairs in bench/)")
    ap.add_argument("--runs", type=int, default=5, help="runs per binary (default 5)")
    ap.add_argument("--cpc-flags", default="", help="extra cpc flags, e.g. --cpc-flags=-O0")
    ap.add_argument("--gcc", default="O0,O1,O2", help="gcc levels to compare (default O0,O1,O2)")
    ap.add_argument("--out", default=os.path.join(ROOT, "report", "bench_result.md"))
    args = ap.parse_args()

    names = args.names or sorted(f[:-3] for f in os.listdir(BENCH)
                                 if f.endswith(".cp") and os.path.exists(os.path.join(BENCH, f[:-3] + ".c")))
    levels = [l.strip().lstrip("-") for l in args.gcc.split(",") if l.strip()]
    ref = "O2" if "O2" in levels else levels[-1]
    cpc_flags = shlex.split(args.cpc_flags)
    os.makedirs(OUT, exist_ok=True)

    print("building cpc ...", flush=True)
    sh(["sh", "scripts/compile.sh"])
    gcc_version = sh(["gcc", "--version"]).stdout.splitlines()[0]
    try:
        commit = sh(["git", "log", "-1", "--format=%h %s"]).stdout.strip()
        if sh(["git", "status", "--porcelain"]).stdout.strip():
            commit += " (+ uncommitted changes)"
    except subprocess.CalledProcessError:
        commit = "unknown"

    results = []
    for n in names:
        src_cp, src_c = os.path.join("bench", n + ".cp"), os.path.join("bench", n + ".c")
        if not (os.path.exists(os.path.join(ROOT, src_cp)) and os.path.exists(os.path.join(ROOT, src_c))):
            sys.exit(f"no benchmark pair bench/{n}.cp + bench/{n}.c")
        print(f"{n:14}", end=" ", flush=True)
        variants = [("cpc", [os.path.join(ROOT, "cpc"), src_cp, *cpc_flags, "-o", os.path.join(OUT, n + ".cpc")],
                     os.path.join(OUT, n + ".cpc"))]
        for l in levels:
            exe = os.path.join(OUT, f"{n}.{l}")
            variants.append((l, ["gcc", "-" + l, "-o", exe, src_c, "-lm"], exe))

        r = {"name": n, "desc": describe(n), "v": {}}
        for key, cmd, exe in variants:
            build = timed_build(cmd)
            m = measure(exe, args.runs)
            m["build"] = build
            m["size"] = os.path.getsize(exe)
            r["v"][key] = m
        expect = r["v"][ref]["out"]
        for key, m in r["v"].items():
            if m["out"] != expect:
                sys.exit(f"\nMISMATCH {n} ({key}):\n  got      {m['out']!r}\n  expected {expect!r}")
        r["output"] = expect.strip().splitlines()[-1] if expect.strip() else ""
        r["ratio"] = r["v"]["cpc"]["best"] / max(r["v"][ref]["best"], 1e-4)
        results.append(r)
        print("  ".join(f"{k} {m['best']:.3f}s" for k, m in r["v"].items()) + f"   cpc/{ref} {r['ratio']:.2f}x", flush=True)

    write_report(args, results, levels, ref, gcc_version, commit)
    print(f"\nwrote {os.path.relpath(args.out, ROOT)}")


def write_report(args, results, levels, ref, gcc_version, commit):
    cpu, cores, plat = machine()
    cpc_label = "cpc" + (" " + args.cpc_flags if args.cpc_flags else "")
    keys = ["cpc"] + levels
    label = {"cpc": cpc_label, **{l: "gcc -" + l for l in levels}}
    L = []
    L.append("# Benchmark results: cpc vs gcc\n")
    L.append(f"- date: {datetime.datetime.now().strftime('%Y-%m-%d %H:%M')}")
    L.append(f"- commit: `{commit}`")
    L.append(f"- cpu: {cpu} ({cores} threads), {plat}")
    L.append(f"- gcc: {gcc_version}")
    L.append(f"- runs per binary: {args.runs} (times are the best run; the median is in the detail table)")
    L.append(f"- every binary printed the same output as gcc -{ref}\n")

    L.append("## Summary\n")
    for l in levels:
        g = geomean([r["v"]["cpc"]["best"] / max(r["v"][l]["best"], 1e-4) for r in results])
        word = "slower" if g > 1 else "faster"
        L.append(f"- vs gcc -{l}: geometric mean **{g:.2f}x** the time ({abs(g - 1) * 100:.0f}% {word})")
    mem = geomean([r["v"]["cpc"]["rss"] / max(r["v"][ref]["rss"], 1) for r in results])
    size = geomean([r["v"]["cpc"]["size"] / max(r["v"][ref]["size"], 1) for r in results])
    L.append(f"- peak memory vs gcc -{ref}: geometric mean **{mem:.2f}x**")
    L.append(f"- binary size vs gcc -{ref}: geometric mean **{size:.2f}x** (cpc binaries are static, gcc's link libc dynamically)\n")

    L.append("## Wall time (seconds, best of %d)\n" % args.runs)
    L.append("| benchmark | " + " | ".join(label[k] for k in keys) + f" | cpc / gcc -{ref} |")
    L.append("|---|" + "---:|" * (len(keys) + 1))
    for r in results:
        best = min(r["v"][k]["best"] for k in keys)
        cells = []
        for k in keys:
            s = fmt_s(r["v"][k]["best"])
            cells.append(f"**{s}**" if r["v"][k]["best"] == best else s)
        L.append(f"| {r['name']} | " + " | ".join(cells) + f" | {r['ratio']:.2f}x |")
    L.append("")
    L.append("```mermaid")
    L.append("xychart-beta")
    L.append(f'    title "cpc time relative to gcc -{ref} (1.0 = equal, lower is better)"')
    L.append("    x-axis [" + ", ".join(f'"{r["name"]}"' for r in results) + "]")
    L.append('    y-axis "ratio"')
    L.append("    bar [" + ", ".join(f"{r['ratio']:.2f}" for r in results) + "]")
    L.append("```\n")

    L.append(f"## Peak memory (max rss)\n")
    L.append("| benchmark | " + " | ".join(label[k] for k in keys) + f" | cpc / gcc -{ref} |")
    L.append("|---|" + "---:|" * (len(keys) + 1))
    for r in results:
        ratio = r["v"]["cpc"]["rss"] / max(r["v"][ref]["rss"], 1)
        L.append(f"| {r['name']} | " + " | ".join(fmt_kib(r["v"][k]["rss"]) for k in keys) + f" | {ratio:.2f}x |")
    L.append("")

    L.append("## Build time and binary size\n")
    L.append("| benchmark | " + " | ".join(f"{label[k]} build" for k in keys) + " | "
             + " | ".join(f"{label[k]} size" for k in keys) + " |")
    L.append("|---|" + "---:|" * (2 * len(keys)))
    for r in results:
        L.append(f"| {r['name']} | " + " | ".join(fmt_s(r["v"][k]["build"]) + "s" for k in keys) + " | "
                 + " | ".join(fmt_bytes(r["v"][k]["size"]) for k in keys) + " |")
    L.append("")

    L.append("## Detail\n")
    L.append("| benchmark | what it stresses | binary | best | median | cpu (user+sys) |")
    L.append("|---|---|---|---:|---:|---:|")
    for r in results:
        for i, k in enumerate(keys):
            m = r["v"][k]
            first = (r["name"], r["desc"]) if i == 0 else ("", "")
            L.append(f"| {first[0]} | {first[1]} | {label[k]} | {fmt_s(m['best'])} | {fmt_s(m['median'])} | {fmt_s(m['cpu'])} |")
    L.append("")

    L.append("## Outputs (last line, identical for every binary)\n")
    L.append("| benchmark | output |")
    L.append("|---|---|")
    for r in results:
        L.append(f"| {r['name']} | `{r['output']}` |")
    L.append("")

    os.makedirs(os.path.dirname(args.out), exist_ok=True)
    with open(args.out, "w") as f:
        f.write("\n".join(L))


if __name__ == "__main__":
    main()
