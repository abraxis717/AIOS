#!/usr/bin/env python3
"""Read-only Linux hardware discovery for AIOS deployment."""

import json
import subprocess
from dataclasses import asdict
from pathlib import Path

from controller import Target, DeploymentError


def command(*args):
    return subprocess.check_output(
        args, text=True, timeout=30
    )


def descendants(node):
    yield node

    for child in node.get("children") or []:
        yield from descendants(child)


def occupied(node):
    return any(
        bool(mount)
        for mount in (node.get("mountpoints") or [])
    )


def has_holders(name, sysfs=Path("/sys/class/block")):
    path = sysfs / name / "holders"

    # Missing sysfs information is not proof of safety.
    if not path.is_dir():
        return True

    return any(path.iterdir())


def discover_from_tree(
    tree,
    swaps,
    holder_probe=has_holders,
):
    results = []

    for disk in tree.get("blockdevices", []):
        if disk.get("type") != "disk":
            continue

        nodes = list(descendants(disk))

        names = {
            node.get("path")
            for node in nodes
            if node.get("path")
        }

        mounted = any(occupied(node) for node in nodes)

        active_swap = bool(names.intersection(swaps))

        active_holders = any(
            holder_probe(node["kname"])
            for node in nodes
        )

        complex_children = any(
            node.get("type") not in ("disk", "part")
            for node in nodes
        )

        external = disk.get("tran") == "usb"

        protected = (
            not external
            or active_swap
            or active_holders
            or complex_children
        )

        target = Target(
            device=disk["path"],
            model=(disk.get("model") or "").strip(),
            serial=(disk.get("serial") or "").strip(),
            capacity=int(disk.get("size") or 0),
            sector_size=int(disk.get("log-sec") or 0),
            external=external,
            mounted=mounted,
            protected=protected,
            read_only=any(
                bool(node.get("ro")) for node in nodes
            ),
        )

        reasons = []

        try:
            target.validate()
        except DeploymentError as exc:
            reasons.append(str(exc))

        if active_swap:
            reasons.append("Active swap")

        if active_holders:
            reasons.append("Active or unknown block holders")

        if complex_children:
            reasons.append("Complex block-device topology")

        results.append({
            "target": asdict(target),
            "eligible": not reasons,
            "reasons": reasons,
            "children": sorted(names),
        })

    return results


def discover():
    tree = json.loads(command(
        "lsblk",
        "--json",
        "--bytes",
        "--paths",
        "--output",
        "NAME,KNAME,PATH,TYPE,SIZE,MODEL,SERIAL,"
        "TRAN,RO,RM,LOG-SEC,MOUNTPOINTS",
    ))

    # --paths can also qualify KNAME.
    for disk in tree.get("blockdevices", []):
        for node in descendants(disk):
            node["kname"] = Path(node["kname"]).name

    swaps = set()

    for line in Path("/proc/swaps").read_text().splitlines()[1:]:
        fields = line.split()

        if fields:
            swaps.add(str(Path(fields[0]).resolve()))

    return discover_from_tree(tree, swaps)


def main():
    records = discover()

    print(json.dumps(records, indent=2))

    print(f"DISCOVERED_DISKS={len(records)}")

    print(
        "ELIGIBLE_DISKS="
        + str(sum(record["eligible"] for record in records))
    )

    print("DISCOVERY_MODE=READ_ONLY")
    print("PHYSICAL_WRITES=NONE")


if __name__ == "__main__":
    main()
