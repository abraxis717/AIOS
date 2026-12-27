"""Interactive AIOS USB deployment planning frontend."""

import argparse
import json
import platform
import sys

from pathlib import Path

from bundle import verify_bundle
from controller import authorization_phrase


def progress(name, completed, total):
    percent = 100 * completed / max(total, 1)

    print(
        f"VERIFY {name}: {percent:6.2f}% "
        f"{completed}/{total} bytes",
        flush=True,
    )


def main():
    parser = argparse.ArgumentParser(
        description="AIOS portable USB deployment"
    )

    parser.add_argument(
        "--bundle",
        type=Path,
        required=True,
    )

    parser.add_argument(
        "--inventory-only",
        action="store_true",
    )

    args = parser.parse_args()

    print("====================================")
    print(" AIOS PORTABLE DEPLOYMENT")
    print("====================================")

    print(f"HOST={platform.system()}")
    print("MODE=PLANNING_ONLY")
    print("PHYSICAL_DEPLOYMENT_ENABLED=false")

    if platform.system() != "Linux":
        raise RuntimeError(
            "Host hardware adapter not qualified"
        )

    from linux_adapter import discover
    from authorization import create_bound_plan

    print("[1/3] Verifying deployment bundle")

    manifest = verify_bundle(
        args.bundle, progress
    )

    print(
        f"VERSION={manifest['version']}"
    )

    print(
        f"SOURCE_COMMIT="
        f"{manifest['source_commit']}"
    )

    print("[2/3] Discovering storage devices")

    records = discover()

    eligible = []

    for record in records:
        target = record["target"]

        description = (
            f"{target['device']} "
            f"{target['model']} "
            f"{target['capacity'] / 1e9:.2f} GB"
        )

        if record["eligible"]:
            eligible.append(record)

            print(
                f"[{len(eligible)}] "
                f"{description}"
            )

            print(
                f"    Serial: "
                f"{target['serial']}"
            )

        else:
            print(f"[EXCLUDED] {description}")

            for reason in record["reasons"]:
                print(f"    {reason}")

    print(f"ELIGIBLE_DISKS={len(eligible)}")

    if args.inventory_only:
        print("INVENTORY_ONLY=PASS")
        print("PHYSICAL_WRITES=NONE")
        return

    if not eligible:
        print("No eligible external USB target.")
        print("PHYSICAL_WRITES=NONE")
        return

    if not sys.stdin.isatty():
        raise RuntimeError(
            "Interactive terminal required"
        )

    selection = input(
        "Select target number, or q to quit: "
    ).strip()

    if selection.lower() == "q":
        print("CANCELLED=true")
        print("PHYSICAL_WRITES=NONE")
        return

    if not selection.isdigit():
        raise RuntimeError("Invalid selection")

    index = int(selection) - 1

    if not 0 <= index < len(eligible):
        raise RuntimeError(
            "Selection outside inventory"
        )

    device = eligible[index]["target"]["device"]

    print("[3/3] Binding deployment plan")

    plan = create_bound_plan(
        args.bundle, device
    )

    print(json.dumps(plan, indent=2))

    print()
    print(
        "Future destructive authorization: "
        + authorization_phrase(plan)
    )

    print(
        "Physical deployment is disabled "
        "in this qualification build."
    )

    print("PLAN=PASS")
    print("PHYSICAL_WRITES=NONE")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(
            f"AIOS ERROR: {exc}",
            file=sys.stderr,
        )
        sys.exit(1)
