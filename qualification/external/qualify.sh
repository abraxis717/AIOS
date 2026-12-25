#!/usr/bin/env bash
# Builds and installs the committed library, builds the external fixture against that
# installation as a project of its own, runs every stage and writes a receipt.
#
#   qualify.sh OUT.json [RUNS] [SOAK_SECONDS]        3 runs, 300 s of soak
#
# Nothing else should run on the computer meanwhile: the latencies are of this machine at
# this time. All runs are in the receipt, not the best. Linux; needs git, CMake, python3.
set -euo pipefail
out=$(realpath -m "${1:?usage: qualify.sh OUT.json [RUNS] [SOAK_SECONDS]}") runs=${2:-3} soak=${3:-300}
repo=$(cd "$(dirname "$0")/../.." && pwd); cd "$repo"
# Receipts may be new or changed; nothing else.
[ -z "$(git status --porcelain -- . ':(exclude)qualification/*_receipt.json')" ] || { echo "commit first: the receipt names a commit" >&2; exit 1; }
work=$(mktemp -d); trap 'rm -rf -- "$work"' EXIT
mkdir "$work/source"; git archive HEAD -- . ':(exclude)distribution' ':(exclude)desktop' | tar -x -C "$work/source"
quietly() { "$@" >>"$work/log" 2>&1 || { tail -30 "$work/log" >&2; exit 1; }; }
quietly cmake -S "$work/source" -B "$work/library" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$work/installed" -DBUILD_TESTING=OFF
quietly cmake --build "$work/library" --parallel
quietly cmake --install "$work/library"
# Away from the source: whatever is not installed cannot be found by accident.
mv "$work/source/qualification/external" "$work/fixture"; rm -r -- "$work/source" "$work/library"
quietly cmake -S "$work/fixture" -B "$work/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$work/installed"
quietly cmake --build "$work/build" --parallel
export XDG_RUNTIME_DIR=$work/run; mkdir -m 700 "$XDG_RUNTIME_DIR"
status=0
for i in $(seq "$runs"); do
    echo "run $i" ; "$work/build/external_fixture" --report "$work/run-$i.json" resources contexts dependencies governance service matrix devices device_matrix latency >"$work/run-$i.txt" 2>&1 || status=$?
    grep -E '^SUITE|FAIL' "$work/run-$i.txt" || tail -5 "$work/run-$i.txt"      # whatever it said last
done
echo "soak, $soak s"; "$work/build/external_fixture" --seconds "$soak" --report "$work/soak.json" soak >"$work/soak.txt" 2>&1 || status=$?
grep -E '^SUITE|FAIL|rounds' "$work/soak.txt" || tail -5 "$work/soak.txt"
python3 - "$work" "$out" "$status" "$runs" <<'PY'
import hashlib, json, os, platform, re, subprocess, sys
work, out, status, runs = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
say = lambda *c: subprocess.run(c, capture_output=True, text=True, check=True).stdout.strip()
def report(name):
    try:
        return json.load(open(f"{work}/{name}.json"))
    except ValueError:                      # it stopped within it
        return {"unfinished": open(f"{work}/{name}.txt").read()[-2000:]}
library = [os.path.join(d, f) for d, _, files in os.walk(work + "/installed") for f in files if re.fullmatch(r"libaios\.so\.\d+\.\d+\.\d+", f)][0]
fixture = work + "/build/external_fixture"
includes = sorted({i for d, _, files in os.walk(work + "/fixture") for f in files if f.endswith((".c", ".h")) for i in re.findall(r'#include ["<]([^">]+)', open(os.path.join(d, f)).read())})
reports = [report(f"run-{i}") for i in range(1, runs + 1)]
soak = report("soak")
bad = status or any("unfinished" in r for r in reports + [soak])
all_requests = [r["requests"] for r in reports + [soak] if "requests" in r]
receipt = {
    "format": 1, "phase": "AIOS_S10_EXTERNAL_INTEGRATION", "status": "FAIL" if bad else "PASS",
    "source_head": say("git", "rev-parse", "HEAD"), "source_digest": say("qualification/ci_plan.sh", "digest"),
    "library": {"version": re.search(r"so\.(.*)", library)[1], "sha256": hashlib.sha256(open(library, "rb").read()).hexdigest()},
    "fixture": {"sha256": hashlib.sha256(open(fixture, "rb").read()).hexdigest(), "aios_headers": [i for i in includes if i.startswith("aios/")],
                "own_headers": [i for i in includes if os.path.exists(f"{work}/fixture/{i}")], "symbols_of_aios": sorted({s.split("@")[0] for s in re.findall(r" U (aios_\S+)", say("nm", "-D", fixture))})},
    "capacity": "declared by the fixture, except for two runtimes in one process, which measure the host",
    "platform": {"system": platform.platform(), "processors": os.cpu_count(), "compiler": say("cc", "--version").splitlines()[0]},
    "requests": {k: sum(r[k] for r in all_requests) for k in (all_requests[0] if all_requests else {})},
    "assertions": sum(v.get("assertions", 0) for r in reports + [soak] for v in r.values() if isinstance(v, dict)),
    "runs": reports, "soak": soak,
    "real_external_application": False, "devices": "simulated; none of them is hardware", "physical_hardware": "NOT_TESTED", "darwin": "DEFERRED_LOCAL_HOST", "production_qualified": False}
with open(out, "w") as f:
    json.dump(receipt, f, indent=1); f.write("\n")
print("STATUS=" + receipt["status"], "SHA256=" + hashlib.sha256(open(out, "rb").read()).hexdigest())
sys.exit(bad and 1 or 0)
PY
