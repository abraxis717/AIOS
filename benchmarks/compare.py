#!/usr/bin/env python3
"""Runs the same benchmark program on two libraries, alternating, and compares.

  compare.py --program bench --baseline DIR --candidate DIR [--rounds 12]
             [--only authorize,allocate] [--json out.json] [--label TEXT]

DIR contains libaios.so.1. The program is compiled once, so workload, compiler and
flags are the same for both. Each round runs both in random order; the ratio within
a round is what is judged, so that a slow phase of the machine meets both sides.

Verdicts, from a bootstrapped 95 % interval of the median ratio (material: 5 %):
  IMPROVED      the whole interval is better by more than the material change
  REGRESSED     the whole interval is worse by more than that
  UNCHANGED     the whole interval lies within it
  INCONCLUSIVE  anything else: within the variability of the measurement
"""
import argparse, json, os, platform, random, re, statistics, subprocess, sys, time

WORKLOADS = """authorize authorize_contended allocate allocate_contended sync sync_contended submit
throughput1 throughput4 throughput4_1us throughput4_10us stream stream_spin stream4_1us stream4_3us wake wake_spin wake_sparse ramp idle
completions communicate publication_contended admission contraction""".split()
HIGHER_IS_BETTER = (".mops", ".mtasks")
MATERIAL = 0.05

def run(program, library, workload):
    env = {"PATH": os.environ["PATH"], "LD_LIBRARY_PATH": os.path.abspath(library)}
    p = subprocess.run([os.path.abspath(program), workload], env=env, capture_output=True, text=True, timeout=120)
    if p.returncode:
        sys.exit(f"{workload} on {library} failed: {p.stderr}")
    return {m[1]: float(m[2]) for m in re.finditer(r"^M (\S+) (\S+)$", p.stdout, re.M)}

def interval(ratios, rng):
    n = len(ratios)
    medians = sorted(statistics.median(rng.choices(ratios, k=n)) for _ in range(2000))
    return medians[50], medians[1949]

def judge(name, a, b, rng):
    pairs = [(x, y) for x, y in zip(a, b)]
    if all(x == y for x, y in pairs):
        return 1.0, (1.0, 1.0), "UNCHANGED"
    if any(x <= 0 for x, _ in pairs):
        return None, None, "INCONCLUSIVE"
    ratios = [y / x for x, y in pairs]
    low, high = interval(ratios, rng)
    worse, better = ("REGRESSED", "IMPROVED")
    if name.endswith(HIGHER_IS_BETTER):
        worse, better = better, worse
    verdict = (better if high < 1 - MATERIAL else worse if low > 1 + MATERIAL else
               "UNCHANGED" if low >= 1 - MATERIAL and high <= 1 + MATERIAL else "INCONCLUSIVE")
    return statistics.median(ratios), (low, high), verdict

def host():
    cpu = next((l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name")), "?")
    memory = next(int(l.split()[1]) * 1024 for l in open("/proc/meminfo") if l.startswith("MemTotal"))
    hypervisor = any("hypervisor" in l for l in open("/proc/cpuinfo") if l.startswith("flags"))
    return {"cpu": cpu, "processors": os.cpu_count(), "memory_bytes": memory, "virtual_machine": hypervisor,
            "kernel": platform.release(), "libc": " ".join(platform.libc_ver())}

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--program", required=True); p.add_argument("--baseline", required=True)
    p.add_argument("--candidate", required=True); p.add_argument("--rounds", type=int, default=12)
    p.add_argument("--only", default=""); p.add_argument("--json"); p.add_argument("--label", default="")
    p.add_argument("--all", action="store_true", help="also print what did not change")
    o = p.parse_args()
    workloads = [w for w in o.only.split(",") if w] or WORKLOADS
    rng = random.Random(8)
    results, begun = [], time.time()
    for w in workloads:
        sides = {"baseline": [], "candidate": []}
        for side in sides:                      # warm-up, not counted
            run(o.program, getattr(o, side), w)
        for _ in range(o.rounds):
            for side in rng.sample(list(sides), 2):
                sides[side].append(run(o.program, getattr(o, side), w))
        for name in sides["baseline"][0]:
            a, b = ([r[name] for r in sides[s]] for s in ("baseline", "candidate"))
            ratio, ci, verdict = judge(name, a, b, rng)
            if name.endswith(("max_ns", "switches")) and verdict != "UNCHANGED":
                verdict = "REPORTED"            # single events; shown, not judged
            q = lambda v: statistics.quantiles(v, n=4) if len(v) > 1 else [v[0]] * 3
            results.append({"metric": name, "baseline": statistics.median(a), "candidate": statistics.median(b),
                            "baseline_quartiles": q(a)[::2], "candidate_quartiles": q(b)[::2],
                            "ratio": ratio, "ratio_ci95": ci, "verdict": verdict})
    width = max(len(r["metric"]) for r in results)
    for r in results:
        if o.all or r["verdict"] != "UNCHANGED":
            ci = "[%.2f %.2f]" % tuple(r["ratio_ci95"]) if r["ratio_ci95"] else "-"
            print(f"{r['metric']:{width}} {r['baseline']:12.1f} -> {r['candidate']:12.1f}  "
                  f"x{r['ratio'] or 0:5.2f} {ci:13} {r['verdict']}")
    counts = {v: sum(r["verdict"] == v for r in results) for v in
              ("IMPROVED", "UNCHANGED", "INCONCLUSIVE", "REGRESSED", "REPORTED")}
    print(" ".join(f"{k}={v}" for k, v in counts.items()), f"seconds={time.time() - begun:.0f}")
    if o.json:
        with open(o.json, "w") as f:
            json.dump({"label": o.label, "rounds": o.rounds, "material_change": MATERIAL, "host": host(),
                       "verdicts": counts, "results": results}, f, indent=1)

if __name__ == "__main__":
    main()
