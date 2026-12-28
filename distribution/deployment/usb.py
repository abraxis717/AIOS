#!/usr/bin/env python3
"""AIOS USB deployment command.

Physical deployment remains disabled until its backend
has completed qualification.
"""

import argparse
import json
import platform
import sys
from pathlib import Path

from bundle import SMALLEST_TARGET_BYTES, verify_bundle
from controller import Target, create_plan
from image_writer import construct


def discover():
    host = platform.system()

    if host == "Linux":
        from linux_adapter import discover as scan
        return scan()

    raise RuntimeError(
        f"Hardware adapter not qualified: {host}"
    )


def show_devices(records):
    print("AIOS USB DEVICE INVENTORY")
    print()

    for index, record in enumerate(records, 1):
        target = record["target"]

        status = (
            "ELIGIBLE"
            if record["eligible"]
            else "EXCLUDED"
        )

        print(
            f"[{index}] {target['device']} "
            f"{target['model']} "
            f"{target['capacity'] / 1e9:.2f} GB "
            f"{status}"
        )

        print(f"    Serial: {target['serial']}")

        for reason in record["reasons"]:
            print(f"    Reason: {reason}")

    print()
    print(
        "ELIGIBLE_DISKS="
        + str(sum(r["eligible"] for r in records))
    )


def main():
    parser = argparse.ArgumentParser(
        prog="aios-usb",
        description="AIOS deployment toolkit",
    )

    commands = parser.add_subparsers(
        dest="command",
        required=True,
    )

    listing = commands.add_parser(
        "list", help="Discover external devices"
    )
    listing.add_argument(
        "--json", action="store_true"
    )

    verify = commands.add_parser(
        "verify", help="Verify deployment bundle"
    )
    verify.add_argument("bundle", type=Path)

    plan = commands.add_parser(
        "plan", help="Plan deployment without writing"
    )
    plan.add_argument("bundle", type=Path)
    plan.add_argument("device")

    image = commands.add_parser(
        "image", help="Construct a raw disk image"
    )
    image.add_argument("bundle", type=Path)
    image.add_argument("output", type=Path)
    image.add_argument(
        "--capacity",
        type=int,
        default=SMALLEST_TARGET_BYTES,
    )

    commands.add_parser(
        "deploy",
        help="Physical deployment (not yet qualified)",
    )

    args = parser.parse_args()

    if args.command == "list":
        records = discover()

        if args.json:
            print(json.dumps(records, indent=2))
        else:
            show_devices(records)

    elif args.command == "verify":
        verify_bundle(args.bundle)
        print("BUNDLE_INTEGRITY=PASS")

    elif args.command == "plan":
        records = discover()

        matches = [
            record for record in records
            if record["target"]["device"] == args.device
        ]

        if len(matches) != 1:
            raise RuntimeError(
                "Target not uniquely discovered"
            )

        record = matches[0]

        if not record["eligible"]:
            raise RuntimeError(
                "Target excluded: "
                + "; ".join(record["reasons"])
            )

        result = create_plan(
            args.bundle,
            Target(**record["target"]),
        )

        print(json.dumps(result, indent=2))
        print("MODE=DRY_RUN")

    elif args.command == "image":
        construct(
            args.bundle,
            args.output,
            args.capacity,
        )

    elif args.command == "deploy":
        raise RuntimeError(
            "Physical deployment backend not qualified"
        )

    print("PHYSICAL_WRITES=NONE")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"AIOS ERROR: {exc}", file=sys.stderr)
        sys.exit(1)
