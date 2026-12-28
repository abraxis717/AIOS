#!/usr/bin/env python3
"""Platform-independent AIOS deployment planning."""

import argparse
import hashlib
import json
import re
import time
from dataclasses import asdict, dataclass
from pathlib import Path

from bundle import SMALLEST_TARGET_BYTES, deployment_geometry, verify_bundle


class DeploymentError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise DeploymentError(message)


@dataclass(frozen=True)
class Target:
    device: str
    model: str
    serial: str
    capacity: int
    sector_size: int
    external: bool
    mounted: bool
    protected: bool
    read_only: bool

    def validate(self):
        require(bool(self.device.strip()), "Missing device")
        require(bool(self.model.strip()), "Missing model")
        require(bool(self.serial.strip()), "Missing serial")

        require(
            type(self.capacity) is int,
            "Invalid capacity type",
        )
        require(
            type(self.sector_size) is int,
            "Invalid sector size type",
        )

        for value in (
            self.external,
            self.mounted,
            self.protected,
            self.read_only,
        ):
            require(type(value) is bool, "Invalid safety flag")

        require(self.external, "Target is not external")
        require(not self.mounted, "Target has mounted filesystems")
        require(not self.protected, "Target is protected")
        require(not self.read_only, "Target is read-only")

        require(
            self.sector_size == 512,
            "Unsupported logical sector size",
        )

        require(
            self.capacity >= SMALLEST_TARGET_BYTES,
            "Target capacity below 2 GB",
        )

        require(
            self.capacity % self.sector_size == 0,
            "Unaligned device capacity",
        )

    def identity(self):
        return (
            self.device,
            self.model,
            self.serial,
            self.capacity,
            self.sector_size,
        )


def canonical_digest(value):
    encoded = json.dumps(
        value,
        sort_keys=True,
        separators=(",", ":"),
    ).encode()

    return hashlib.sha256(encoded).hexdigest()


def create_plan(bundle, target):
    target.validate()

    bundle = Path(bundle).resolve()

    verify_bundle(bundle)

    manifest = json.loads(
        (bundle / "manifest.json").read_text()
    )

    require(
        target.capacity >= manifest["minimum_target_bytes"],
        "Target below bundle minimum capacity",
    )

    geometry = deployment_geometry(
        target.capacity,
        manifest["schema"],
        target.sector_size,
    )

    plan = {
        "schema": 1,
        "operation": "deploy-aios-usb",
        "target": asdict(target),
        "bundle": str(bundle),
        "manifest_sha256": canonical_digest(manifest),
        "geometry": geometry,
        "destructive": True,
    }

    plan["plan_sha256"] = canonical_digest(plan)

    return plan


def authorization_phrase(plan):
    return "ERASE-AIOS-" + plan["plan_sha256"][:16].upper()


def validate_authorization(plan, phrase, observed):
    observed.validate()

    original = Target(**plan["target"])
    original.validate()

    require(
        original.identity() == observed.identity(),
        "Target identity changed after planning",
    )

    unsigned = dict(plan)
    expected = unsigned.pop("plan_sha256")

    require(
        canonical_digest(unsigned) == expected,
        "Deployment plan changed",
    )

    require(
        phrase == authorization_phrase(plan),
        "Authorization phrase mismatch",
    )

    return True


class TransferProgress:
    def __init__(self, total, label, emit=print):
        require(total > 0, "Invalid transfer size")

        self.total = total
        self.label = label
        self.emit = emit
        self.started = time.monotonic()
        self.last = self.started
        self.completed = 0

    def update(self, completed):
        require(
            self.completed <= completed <= self.total,
            "Invalid progress update",
        )

        self.completed = completed
        now = time.monotonic()

        if completed != self.total and now - self.last < 0.5:
            return

        elapsed = max(now - self.started, 0.001)
        rate = completed / elapsed
        remaining = (self.total - completed) / max(rate, 1)

        self.emit(
            f"{self.label}: "
            f"{100 * completed / self.total:6.2f}% "
            f"{completed}/{self.total} bytes "
            f"{rate / 1024**2:.2f} MiB/s "
            f"ETA={remaining:.1f}s"
        )

        self.last = now


def main():
    parser = argparse.ArgumentParser(
        description="AIOS deployment dry-run planner"
    )

    parser.add_argument("--bundle", type=Path, required=True)
    parser.add_argument("--target-json", type=Path, required=True)

    args = parser.parse_args()

    target = Target(
        **json.loads(args.target_json.read_text())
    )

    plan = create_plan(args.bundle, target)

    print(json.dumps(plan, indent=2))
    print("MODE=DRY_RUN")
    print("PHYSICAL_WRITES=NONE")


if __name__ == "__main__":
    main()
