#!/usr/bin/env python3
"""What an image needs for one machine: from an inventory to a build plan.

    target_plan.py plan --portable                    no particular machine; adds nothing
    target_plan.py plan --target-host                 the machine that this runs on
    target_plan.py plan --target-snapshot FILE|-      another one, from `aiosctl inventory --json` there
                        [--profile desktop] [--collector AIOSCTL] [--dry-run | --output FILE]
    target_plan.py verify PLAN
    target_plan.py compose PLAN --profile KIND --package-list FILE [--plan-out FILE]
    target_plan.py compare PLAN --release-dir DIRECTORY

A plan can only name groups of distribution/arch/archiso/target/policy.json. It is never
trusted: whoever takes one derives it again from its devices and the policy, and refuses
it if one byte of what matters differs. No text of an inventory gets into a package list, a
path or a command. Nothing is installed and no module is loaded here.
"""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import threading

from pathlib import Path

POLICY = Path(__file__).resolve().parents[1] / "arch/archiso/target/policy.json"
SCHEMA, VERSION, NOTE = "aios-target-plan", 1, "aios-image-target"
SNAPSHOT_BYTES = 4 << 20            # AIOS_INVENTORY_JSON_MAX
PLAN_BYTES = 65536
NODES, RELATIONS, FACTS, DEVICES = 1 << 18, 1 << 19, 1 << 20, 64
COLLECT_SECONDS = 15
PROFILES = ("core", "desktop", "extended")
KINDS = ("gpu", "accelerator", "network")
STATES = {"reported", "derived", "unavailable", "denied", "unsupported", "contradictory", "truncated"}
CUTS = {"processors", "pci", "graphics", "time"}
ID = re.compile(r"0x[0-9a-f]{4}")
ADDRESS = re.compile(r"[0-9a-f]{4,8}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]")
NAME = re.compile(r"[a-z0-9][a-z0-9_.+-]{0,63}")
UNKNOWN = {     # all that a plan can say about what is not known
    "driver-unbound": "a graphics or accelerator device had no driver when it was seen",
    "driver-other": "a device was bound to a driver that its group does not name",
    "source-not-linux": "the machine was seen by another system: that Linux drives its devices is not shown",
    "source-virtual": "a virtual machine was seen, not the computer below it",
    "source-recorded": "the evidence is a recorded tree, not a running system",
    "device-unmatched": "a graphics or accelerator device is not in the policy; it has generic support only",
    "device-unidentified": "a graphics or accelerator device has no PCI numbers",
    "processors-cut": "not all processors could be read",
    "device-undescribed": "a device of a graphics or accelerator class was listed on the bus, and the system said nothing more about it",
    "function-unclassified": "a PCI function did not say what class of device it is",
    "network-unidentified": "a network controller has no PCI numbers, so whether it needs firmware is not known",
    "graphics-unreadable": "the system's list of graphics devices could not be read; one that is on no bus may be missing",
}


class PlanError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise PlanError(message)


# --- strict reading ----------------------------------------------------------

def parse(data, limit, what):
    require(len(data) <= limit, f"{what}: longer than {limit} bytes")

    def pairs(items):
        result = {}
        for key, value in items:
            require(key not in result, f"{what}: a key appears twice")
            result[key] = value
        return result

    def number(text):
        raise PlanError(f"{what}: whole numbers only")

    def whole(text):
        require(len(text) <= 20, f"{what}: a number is too long")
        return int(text)

    try:
        return json.loads(data.decode("utf-8"), object_pairs_hook=pairs,
                          parse_float=number, parse_constant=number, parse_int=whole)
    except (UnicodeDecodeError, json.JSONDecodeError, RecursionError) as error:
        raise PlanError(f"{what}: not valid JSON ({type(error).__name__})") from None


def read_bounded(path, limit, what):
    if str(path) == "-":
        data = sys.stdin.buffer.read(limit + 1)
    else:
        path = Path(path)
        require(path.is_file(), f"{what}: no such file")
        with path.open("rb") as stream:
            data = stream.read(limit + 1)
    require(data, f"{what}: empty")
    require(len(data) <= limit, f"{what}: longer than {limit} bytes")
    return data


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), ensure_ascii=True).encode()


def load_policy(path=POLICY):
    raw = Path(path).read_bytes()
    policy = parse(raw, PLAN_BYTES, "policy")
    require(isinstance(policy, dict) and policy.get("schema") == "aios-target-policy"
            and policy.get("version") == 1, "policy: unknown version")
    seen = set()
    for name, group in policy["groups"].items():
        match = group["match"]
        require(NAME.fullmatch(name) and match["kind"] in KINDS and ID.fullmatch(match["vendor"])
                and set(group["profiles"]) <= set(PROFILES), f"policy: group {name}")
        require((match["kind"], match["vendor"]) not in seen, f"policy: {name} matches what another does")
        seen.add((match["kind"], match["vendor"]))
        for item in group["packages"] + group["own_packages"] + group["modules"]:
            require(isinstance(item, str) and NAME.fullmatch(item), f"policy: a name in {name}")
        require(all(p.startswith("aios-") for p in group["own_packages"])
                and not any(p.startswith("aios-") for p in group["packages"]), f"policy: origin in {name}")
    return policy, hashlib.sha256(raw).hexdigest()


# --- the inventory -------------------------------------------------------------

class Snapshot:
    """An inventory that was checked from end to end before anything is taken from it."""

    def __init__(self, data):
        top = parse(data, SNAPSHOT_BYTES, "inventory")
        require(isinstance(top, dict) and top.get("schema") == "aios-inventory", "inventory: not an inventory of AIOS")
        require(type(top.get("version")) is int and top["version"] == 1, "inventory: a version that this planner does not know")
        require(re.fullmatch(r"[0-9a-f]{16}", str(top.get("fingerprint"))), "inventory: no fingerprint")
        require(type(top.get("recorded")) is bool and type(top.get("changing")) is bool, "inventory: malformed header")
        cut = top.get("truncated")
        require(isinstance(cut, list) and all(isinstance(c, str) and c in CUTS for c in cut), "inventory: malformed header")
        nodes, relations = top.get("nodes"), top.get("relations")
        require(isinstance(nodes, list) and 1 <= len(nodes) <= NODES
                and isinstance(relations, list) and len(relations) <= RELATIONS, "inventory: number of nodes or relations")
        seen, facts = set(), 0
        for i, node in enumerate(nodes):
            require(isinstance(node, dict) and type(node.get("id")) is int and node["id"] == i, "inventory: a node's number is missing, double or out of order")
            parent = node.get("in")
            # A container comes before what it contains, so there can be no circle.
            require((parent is None) if i == 0 else (type(parent) is int and 0 <= parent < i), "inventory: a node is not inside an earlier one")
            require(all(isinstance(node.get(k), str) and len(node[k]) <= 512 for k in ("kind", "key")), "inventory: a node without kind or key")
            identity = (node["kind"], parent, node["key"])
            require(identity not in seen, "inventory: the same unit twice")
            seen.add(identity)
            require(isinstance(node.get("facts"), dict), "inventory: a node without facts")
            facts += len(node["facts"])
            require(facts <= FACTS, "inventory: too many facts")
            for fact in node["facts"].values():
                require(isinstance(fact, dict) and fact.get("state") in STATES, "inventory: a fact without a state")
                known = fact["state"] in ("reported", "derived")
                require(known == ("value" in fact) and (not known or type(fact["value"]) in (int, str)), "inventory: a fact whose value does not fit to its state")
        require(nodes[0]["kind"] == "machine", "inventory: the first node is not the machine")
        for r in relations:
            require(isinstance(r, dict) and isinstance(r.get("kind"), str)
                    and all(type(r.get(k)) is int and 0 <= r[k] < len(nodes) for k in ("from", "to")), "inventory: a relation to nowhere")
        self.nodes, self.relations, self.cut, self.changing, self.recorded = nodes, relations, set(cut), top["changing"], top["recorded"]

    def get(self, node, name, kind=None):
        fact = node["facts"].get(name)
        value = fact.get("value") if fact else None
        return value if kind is None or type(value) is kind else None

    def numbers(self, function):
        """Vendor and device of a PCI function, as text of a fixed form, or None."""
        vendor, device = (self.get(function, "pci." + k, int) for k in ("vendor", "device"))
        if function["kind"] != "pci-function" or None in (vendor, device) or not 0 <= max(vendor, device) <= 0xFFFF or min(vendor, device) < 0:
            return None
        return f"0x{vendor:04x}", f"0x{device:04x}"

    def role(self, function):
        """What the class of a PCI function says it is for: "gpu", "accelerator", "network", "" for
        anything else, None if it does not say. The collectors go by the same classes."""
        number = self.get(function, "pci.class", int)
        if number is None or not 0 <= number <= 0xFFFFFF:
            return None
        if number >> 16 == 0x03:
            return "gpu"
        if number >> 16 == 0x12 or number >> 8 == 0x0B40:
            return "accelerator"
        return "network" if number >> 16 == 0x02 or number >> 8 == 0x0C04 else ""

    def survey(self, system):
        """Holds the inventory against itself, so that a part that is missing is not taken for a
        device that is not there. Raises if it contradicts itself. Returns the graphics and
        accelerator devices as (kind, node of the bus, its own node or None), and what is unknown."""
        nodes, functions, units, unknown = self.nodes, [], {}, set()
        above = lambda node: nodes[node["in"]] if node["id"] else {"kind": None}
        for node in nodes:
            kind, up = node["kind"], above(node)
            if kind == "pci-function":
                require(up["kind"] in ("machine", "pci-root", "pci-function"), "the inventory contradicts itself: a PCI function is inside something that is not a bus")
                functions.append(node)
            elif kind in ("gpu", "accelerator"):
                require(up["kind"] in ("pci-function", "platform-device"), "the inventory contradicts itself: a graphics or accelerator device is on nothing that could carry it")
                require(node["in"] not in units, "the inventory contradicts itself: one device is described twice")
                require(up["kind"] != "pci-function" or node["key"] == up["key"], "the inventory contradicts itself: a device has another address than the function that it is")
                units[node["in"]] = node
            elif kind in ("endpoint", "connector"):
                require(up["kind"] in ("gpu", "accelerator"), "the inventory contradicts itself: an endpoint or connector belongs to no device")
        said = self.get(nodes[0], "pci.functions", int)
        require(said is not None, "the inventory does not list PCI devices: what the target has is not known")
        require(said == len(functions), f"the inventory contradicts itself: it counts {said} PCI functions and lists {len(functions)}")
        said, listed = self.get(nodes[0], "graphics.gpus", int), sum(u["kind"] == "gpu" for u in units.values())
        require(said is None or said == listed, f"the inventory contradicts itself: it counts {said} graphics processors and lists {listed}")
        if system == "linux":       # a whole address, with the segment; macOS gives none
            require(all(ADDRESS.fullmatch(f["key"]) for f in functions), "the inventory contradicts itself: a PCI function has no address")
            require(len({f["key"] for f in functions}) == len(functions), "the inventory contradicts itself: two PCI functions have one address")
        for r in self.relations:
            if r["kind"] in ("function", "virtual"):
                require(all(nodes[r[k]]["kind"] == "pci-function" for k in ("from", "to")), "the inventory contradicts itself: a part of a PCI device is none")
        drm = nodes[0]["facts"].get("graphics.drm")
        if drm and "value" not in drm and drm["state"] != "unavailable":
            unknown.add("graphics-unreadable")
        found = []
        for node in functions + [n for n in nodes if n["kind"] == "platform-device"]:
            role, unit = self.role(node) if node["kind"] == "pci-function" else "", units.get(node["id"])
            if unit:
                require(role != "gpu" or unit["kind"] == "gpu", "the inventory contradicts itself: a display controller is described as something else")
                # A picture of the firmware or of software is on any machine. On a function of
                # the bus it only says that the device behind it has no driver of its own.
                if role in ("gpu", "accelerator") or self.get(unit, "gpu.nature", str) not in ("software", "firmware-framebuffer"):
                    found.append((unit["kind"], node, unit))
            elif role in ("gpu", "accelerator"):
                # Linux's collector describes each of them, with a driver or without one.
                require(system != "linux", "the inventory contradicts itself: a graphics or accelerator device is on the bus and is not described")
                found.append((role, node, None))
                unknown.add("device-undescribed")
            elif role is None:
                unknown.add("function-unclassified")
            elif node["kind"] == "platform-device":     # listed for nothing but the device on it
                unknown.add("device-undescribed")
        return found, unknown


def collect(collector):
    """The machine that this runs on, through a pipe; nothing is stored."""
    program = collector or os.environ.get("AIOS_COLLECTOR") or shutil.which("aiosctl")
    require(program and os.access(program, os.X_OK), "no collector: install aios-tools, or name a built aiosctl with --collector")
    process = subprocess.Popen([program, "inventory", "--stable"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE)
    timer = threading.Timer(COLLECT_SECONDS, process.kill)
    timer.start()
    try:
        data = process.stdout.read(SNAPSHOT_BYTES + 1)
        if len(data) > SNAPSHOT_BYTES:
            process.kill()
        status = process.wait()
    finally:
        timer.cancel()
        process.stdout.close()
    require(len(data) <= SNAPSHOT_BYTES, "the collector says more than an inventory may be long")
    require(status == 0, "the collector failed or took too long")
    return data


# --- the plan --------------------------------------------------------------------

def resolve(policy, policy_digest, mode, profile, architecture, devices, unknown):
    """All that matters in a plan follows from these arguments."""
    groups, modules, packages, own = [], set(), set(), set()
    for name, group in sorted(policy["groups"].items()):
        match = group["match"]
        if profile in group["profiles"] and any(d["kind"] == match["kind"] and d["vendor"] == match["vendor"] for d in devices):
            groups.append(name)
            modules |= set(group["modules"])
            packages |= set(group["packages"])
            own |= set(group["own_packages"])
    by = {(g["match"]["kind"], g["match"]["vendor"]): sorted(g["modules"]) for g in policy["groups"].values()}
    plan = {
        "schema": SCHEMA, "version": VERSION, "mode": mode, "profile": profile,
        "target": {"os": "linux", "architecture": architecture},
        "devices": [dict(d, modules=by.get((d["kind"], d["vendor"]), [])) for d in
                    sorted(devices, key=lambda d: (d["kind"], d["vendor"], d["device"]))],
        "groups": groups, "packages": sorted(packages), "own_packages": sorted(own), "modules": sorted(modules),
        "unknown": sorted(unknown), "policy_sha256": policy_digest,
    }
    plan["digest"] = hashlib.sha256(canonical(plan)).hexdigest()
    return plan


def derive(snapshot, policy, policy_digest, profile, collected):
    """From an inventory. Clocks, load, free memory, link speeds and bus numbers have no part in it."""
    machine = snapshot.nodes[0]
    require(not snapshot.cut & {"pci", "graphics", "time"}, "the inventory is incomplete: what it lacks could change the plan. Scan again with higher limits")
    require(not snapshot.changing, "devices came or went while the inventory was made. Scan again")
    architecture = snapshot.get(machine, "machine.architecture", str)
    require(architecture is not None, "the inventory does not say which architecture the target has")
    require(architecture in policy["architectures"], "there is no image for the architecture of the target")
    system = snapshot.get(machine, "os.name", str)
    require(system in ("linux", "darwin"), "the inventory is of a system that this planner does not know")
    known = {(g["match"]["kind"], g["match"]["vendor"]): g for g in policy["groups"].values()}
    (found, unknown), count, places = snapshot.survey(system), {}, {}
    if system != "linux":
        unknown.add("source-not-linux")
    if snapshot.get(machine, "machine.virtual", int):
        unknown.add("source-virtual")
    if snapshot.recorded:
        unknown.add("source-recorded")
    if snapshot.cut:
        unknown.add("processors-cut")

    def add(kind, numbers, key):
        name = (kind, *numbers)
        count[name] = count.get(name, 0) + 1
        if ADDRESS.fullmatch(key):
            places.setdefault("-".join(name), []).append(key)

    for kind, place, unit in found:
        numbers = snapshot.numbers(place)
        if not numbers:
            unknown.add("device-unidentified")
            continue
        add(kind, numbers, place["key"])
        group, driver = known.get((kind, numbers[0])), snapshot.get(unit, "gpu.driver", str) if unit else None
        if not group:
            unknown.add("device-unmatched")
        elif system == "linux" and driver is None:
            unknown.add("driver-unbound")
        elif system == "linux" and driver not in group["modules"]:
            unknown.add("driver-other")
    for node in snapshot.nodes:
        # Network controllers and Fibre Channel, and only those that are more than generic.
        if node["kind"] == "pci-function" and snapshot.role(node) == "network":
            numbers = snapshot.numbers(node)
            if not numbers:
                unknown.add("network-unidentified")
            elif ("network", numbers[0]) in known:
                add("network", numbers, node["key"])
    require(len(count) <= DEVICES and all(n <= DEVICES for n in count.values()), "more devices than a plan may have")
    devices = [{"kind": k, "vendor": v, "device": d, "count": n} for (k, v, d), n in count.items()]
    plan = resolve(policy, policy_digest, "target", profile, architecture, devices, unknown)
    # Not in the digest: where it comes from, and hints that nothing is ever bound by.
    plan["evidence"] = {"collected": collected, "system": system, "virtual": bool(snapshot.get(machine, "machine.virtual", int)),
                        "recorded": snapshot.recorded, "addresses": {k: sorted(v) for k, v in sorted(places.items())}}
    return plan


def portable(policy, policy_digest, profile):
    return resolve(policy, policy_digest, "portable", profile, "x86_64", [], set())


def check_plan(plan, policy, policy_digest):
    """Derives a plan again from its devices, and refuses it if anything else is in it."""
    require(isinstance(plan, dict) and plan.get("schema") == SCHEMA, "plan: not a target plan")
    require(type(plan.get("version")) is int and plan["version"] == VERSION, "plan: unknown version")
    require(plan.get("mode") in ("portable", "target") and plan.get("profile") in PROFILES, "plan: mode or profile")
    target = plan.get("target")
    require(isinstance(target, dict) and target.get("os") == "linux" and target.get("architecture") in policy["architectures"], "plan: there is no image for this target")
    require(plan.get("policy_sha256") == policy_digest, "plan: made with another policy; make it again")
    devices, unknown = plan.get("devices"), plan.get("unknown")
    require(isinstance(devices, list) and len(devices) <= DEVICES and isinstance(unknown, list) and all(isinstance(u, str) and u in UNKNOWN for u in unknown), "plan: malformed")
    bare, seen = [], set()
    for d in devices:
        require(isinstance(d, dict) and d.get("kind") in KINDS and all(isinstance(d.get(k), str) and ID.fullmatch(d[k]) for k in ("vendor", "device"))
                and type(d.get("count")) is int and 1 <= d["count"] <= DEVICES, "plan: a device makes no sense")
        identity = (d["kind"], d["vendor"], d["device"])
        require(identity not in seen, "plan: the same device twice")
        seen.add(identity)
        bare.append({k: d[k] for k in ("kind", "vendor", "device", "count")})
    require(plan["mode"] == "target" or not (devices or unknown), "plan: a portable one names no devices")
    again = resolve(policy, policy_digest, plan["mode"], plan["profile"], target["architecture"], bare, set(unknown))
    evidence = plan.get("evidence")
    if evidence is not None:
        require(plan["mode"] == "target" and isinstance(evidence, dict) and set(evidence) == {"collected", "system", "virtual", "recorded", "addresses"}
                and evidence["collected"] in ("native", "imported") and evidence["system"] in ("linux", "darwin")
                and type(evidence["virtual"]) is bool and type(evidence["recorded"]) is bool and isinstance(evidence["addresses"], dict), "plan: malformed evidence")
        names = {"-".join((d["kind"], d["vendor"], d["device"])) for d in bare}
        require(all(k in names and isinstance(v, list) and len(v) <= DEVICES and all(isinstance(a, str) and ADDRESS.fullmatch(a) for a in v)
                    for k, v in evidence["addresses"].items()), "plan: malformed evidence")
    require({k: v for k, v in plan.items() if k != "evidence"} == again, "plan: it is not what its devices and the policy give")
    return plan


def load_plan(path, policy=None):
    policy, digest = policy or load_policy()
    return check_plan(parse(read_bounded(path, PLAN_BYTES, "plan"), PLAN_BYTES, "plan"), policy, digest)


# --- where it is used -----------------------------------------------------------------

def compose(plan, profile, package_list):
    """Names to add to the package list of the image, which is what mkarchiso installs."""
    require(plan["profile"] == profile, f"the plan is for the {plan['profile']} image, not for {profile}")
    listed = {l.strip() for l in package_list.read_text().splitlines() if l.strip() and not l.startswith("#")}
    return [p for p in plan["packages"] + plan["own_packages"] if p not in listed]


def image_note(profile, plan_file=None, policy=None):
    """What an image says about itself, in /usr/share/aios/target/image.json. Every image has one,
    so that one without a plan is known to be portable and is not merely lacking it."""
    policy, digest = policy or load_policy()
    plan = load_plan(plan_file, (policy, digest)) if plan_file else None
    require(plan is None or plan["profile"] == profile, "the plan is for another image")
    target = bool(plan) and plan["mode"] == "target"
    return {"schema": NOTE, "version": 1, "mode": "target" if target else "portable", "profile": profile, "architecture": policy["architectures"][0],
            "policy_sha256": digest, "plan_digest": plan["digest"] if target else None,
            "plan_file_sha256": hashlib.sha256(Path(plan_file).read_bytes()).hexdigest() if target else None}


def checked_file(directory, name):
    """A file of a release that its SHA256SUMS vouch for, or None if they do not name it."""
    sums = [l.split(maxsplit=1) for l in (directory / "SHA256SUMS").read_text().splitlines()]
    found = [s[0] for s in sums if len(s) == 2 and s[1].lstrip("*") == name]
    if not found:
        return None
    path = directory / name
    require(len(found) == 1 and path.is_file() and not path.is_symlink() and path.stat().st_size <= 4 << 20
            and hashlib.sha256(path.read_bytes()).hexdigest() == found[0], f"{name} is not the one that SHA256SUMS names")
    return path.read_text()


def compare(plan, directory):
    """What a finished image proves about the plan's needs: (status, reasons). It is only read."""
    directory = Path(directory)
    build, listing = checked_file(directory, "build.json"), checked_file(directory, "packages.txt")
    require(build is not None, "the release has no build.json")
    build = json.loads(build)
    missing, open_questions = [], []
    if not str(build.get("image", "")).endswith(f"-{plan['target']['architecture']}.iso"):
        missing.append("architecture " + plan["target"]["architecture"])
    if build.get("profile") != plan["profile"]:
        missing.append("profile " + plan["profile"])
    wanted = plan["packages"] + plan["own_packages"]
    if listing is None:
        open_questions += ["package " + p for p in wanted]
    else:
        have = {l.split("\t")[0] for l in listing.splitlines() if l and not l.startswith("#")}
        missing += ["package " + p for p in wanted if p not in have]
    modules = build.get("target_modules")
    if not isinstance(modules, list):
        open_questions += ["module " + m for m in plan["modules"]]
    else:
        missing += ["module " + m for m in plan["modules"] if m not in modules]
    if missing:
        return "incompatible", missing
    return ("unknown", open_questions) if open_questions else ("compatible", [])


def summary(plan, stream):
    say = lambda *a: print(*a, file=stream)
    evidence = plan.get("evidence")
    say(f"Target      {plan['target']['os']} {plan['target']['architecture']}, image profile {plan['profile']}, mode {plan['mode']}")
    if evidence:
        say(f"Evidence    {evidence['collected']}, seen by {evidence['system']}" + (", of a virtual machine" if evidence["virtual"] else "") + (", from a recording" if evidence["recorded"] else ""))
    say(f"Builder     {os.uname().sysname.lower()} {os.uname().machine} (says nothing about the target)")
    for d in plan["devices"]:
        say(f"Device      {d['count']} x {d['kind']} {d['vendor']}:{d['device']}, driver {' or '.join(d['modules']) or 'not in the policy'}")
    say("Groups      " + (" ".join(plan["groups"]) or "none: the portable image has all that is known to help"))
    say("Packages    " + (" ".join(plan["packages"] + plan["own_packages"]) or "none in addition"))
    say("Modules     " + (" ".join(plan["modules"]) or "none required"))
    for u in plan["unknown"]:
        say("Unknown     " + UNKNOWN[u])
    say("Digest      " + plan["digest"])


def main(argv=None):
    parser = argparse.ArgumentParser(description="From an inventory of a machine to a plan for its image")
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("plan")
    mode = p.add_mutually_exclusive_group(required=True)
    mode.add_argument("--portable", action="store_true")
    mode.add_argument("--target-host", action="store_true")
    mode.add_argument("--target-snapshot", metavar="FILE")
    p.add_argument("--profile", choices=PROFILES, default="desktop")
    p.add_argument("--collector")
    p.add_argument("--output", type=Path)
    p.add_argument("--dry-run", action="store_true")
    for name in ("verify", "compose", "compare"):
        c = commands.add_parser(name)
        c.add_argument("plan")
        if name == "compose":
            c.add_argument("--profile", choices=PROFILES, required=True)
            c.add_argument("--package-list", type=Path, required=True)
            c.add_argument("--policy", type=Path, default=POLICY)
        if name == "compare":
            c.add_argument("--release-dir", type=Path, required=True)
    c = commands.add_parser("note")
    c.add_argument("plan", nargs="?")
    c.add_argument("--profile", choices=PROFILES, required=True)
    c.add_argument("--policy", type=Path, default=POLICY)
    a = parser.parse_args(argv)
    if a.command == "plan":
        require(a.dry_run != bool(a.output), "either --dry-run or --output FILE")
        require(not a.output or not os.path.lexists(a.output), "the output exists already; choose a new name")
        policy, digest = load_policy()
        if a.portable:
            plan = portable(policy, digest, a.profile)
        else:
            data = collect(a.collector) if a.target_host else read_bounded(a.target_snapshot, SNAPSHOT_BYTES, "inventory")
            plan = derive(Snapshot(data), policy, digest, a.profile, "native" if a.target_host else "imported")
        check_plan(plan, policy, digest)
        text = json.dumps(plan, indent=2, sort_keys=True) + "\n"
        require(len(text) <= PLAN_BYTES, "the plan is too long")
        summary(plan, sys.stderr if a.dry_run else sys.stdout)
        if a.dry_run:
            sys.stdout.write(text)
        else:
            with a.output.open("x") as stream:
                stream.write(text)
            print(f"PLAN={a.output}")
    elif a.command == "verify":
        summary(load_plan(a.plan), sys.stdout)
        print("PLAN=VALID")
    elif a.command == "compose":
        print("\n".join(compose(load_plan(a.plan, load_policy(a.policy)), a.profile, a.package_list)))
    elif a.command == "note":
        print(json.dumps(image_note(a.profile, a.plan, load_policy(a.policy)), indent=2))
    else:
        status, reasons = compare(load_plan(a.plan), a.release_dir)
        for r in reasons:
            print(("missing: " if status == "incompatible" else "not proven: ") + r)
        print(f"IMAGE={status.upper()}")
        return 0 if status == "compatible" else 1
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (PlanError, OSError, KeyError, ValueError) as error:
        print(f"AIOS TARGET ERROR: {error}", file=sys.stderr)
        sys.exit(1)
