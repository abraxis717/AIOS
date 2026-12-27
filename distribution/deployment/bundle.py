"""AIOS portable release bundle validation.

This module never opens or modifies block devices.
"""

from __future__ import annotations

import hashlib
import json
import re
import stat
from pathlib import Path

MIB = 1024 * 1024
SCHEMA = 1

EFI_BYTES = 200 * MIB
SYSTEM_BYTES = 1024 * MIB
MIN_TARGET_BYTES = 2_000_000_000

PAYLOADS = {
    "efi": ("EFI.img", EFI_BYTES),
    "system": ("SYSTEM.img", SYSTEM_BYTES),
}

HASH_RE = re.compile(r"[0-9a-f]{64}")
COMMIT_RE = re.compile(r"[0-9a-f]{40}")
TARGET_NAME_RE = re.compile(r"[a-z0-9][a-z0-9_.+-]{0,63}")
VERSION_RE = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")


class BundleError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise BundleError(message)


def regular_file(path):
    require(
        stat.S_ISREG(path.lstat().st_mode),
        f"Not a regular file: {path}",
    )
    return path


def sha256_file(path, progress=None):
    path = regular_file(Path(path))
    total = path.stat().st_size
    done = 0
    digest = hashlib.sha256()

    with path.open("rb") as stream:
        while True:
            chunk = stream.read(4 * MIB)
            if not chunk:
                break

            digest.update(chunk)
            done += len(chunk)

            if progress is not None:
                progress(path.name, done, total)

    require(done == total, f"Size changed: {path}")
    return digest.hexdigest()


def validate_manifest(manifest):
    require(isinstance(manifest, dict), "Invalid manifest")

    require(
        type(manifest.get("schema")) is int
        and manifest["schema"] == SCHEMA,
        "Unsupported manifest schema",
    )

    require(
        manifest.get("architecture") == "x86_64",
        "Unsupported target architecture",
    )

    require(
        manifest.get("boot_mode") == "uefi",
        "Unsupported boot mode",
    )

    version = manifest.get("version")
    require(
        isinstance(version, str)
        and VERSION_RE.fullmatch(version),
        "Invalid release version",
    )

    commit = manifest.get("source_commit")
    require(
        isinstance(commit, str)
        and COMMIT_RE.fullmatch(commit),
        "Invalid source commit",
    )

    require(
        manifest.get("profile") == "desktop",
        "Unsupported release profile",
    )

    require(
        type(manifest.get("minimum_target_bytes")) is int
        and manifest["minimum_target_bytes"]
        >= MIN_TARGET_BYTES,
        "Invalid minimum target capacity",
    )

    payloads = manifest.get("payloads")

    require(
        isinstance(payloads, dict)
        and set(payloads) == set(PAYLOADS),
        "Invalid payload inventory",
    )

    for role, (filename, size) in PAYLOADS.items():
        entry = payloads[role]

        require(
            isinstance(entry, dict),
            f"Invalid payload: {role}",
        )

        require(
            entry.get("file") == filename,
            f"Invalid filename: {role}",
        )

        require(
            type(entry.get("bytes")) is int
            and entry["bytes"] == size,
            f"Invalid payload geometry: {role}",
        )

        digest = entry.get("sha256")

        require(
            isinstance(digest, str)
            and HASH_RE.fullmatch(digest),
            f"Invalid SHA256: {role}",
        )

    # Absent in a portable bundle, and in every one from before there was such a thing:
    # it claims nothing about any machine then.
    if "target" in manifest:
        validate_target(manifest["target"])

    return manifest


def validate_target(target):
    require(isinstance(target, dict), "Invalid target")
    require(
        target.get("schema") == "aios-target-plan"
        and type(target.get("version")) is int
        and target["version"] == 1,
        "Unsupported target plan",
    )

    for name in ("plan_digest", "policy_sha256"):
        require(
            isinstance(target.get(name), str)
            and HASH_RE.fullmatch(target[name]),
            f"Invalid target: {name}",
        )

    require(
        target.get("image") in ("built-for-plan", "compatible"),
        "Invalid target: image",
    )

    for name in ("packages", "modules", "unknown"):
        require(
            isinstance(target.get(name), list)
            and len(target[name]) <= 64
            and all(
                isinstance(item, str)
                and TARGET_NAME_RE.fullmatch(item)
                for item in target[name]
            ),
            f"Invalid target: {name}",
        )

    # What is not known about the machine can not be certified.
    require(
        type(target.get("complete")) is bool
        and target["complete"] == (not target["unknown"]),
        "Invalid target: complete",
    )


def load_manifest(directory):
    path = regular_file(
        Path(directory) / "manifest.json"
    )

    require(
        path.stat().st_size <= 65536,
        "Manifest exceeds size limit",
    )

    return validate_manifest(
        json.loads(path.read_text(encoding="utf-8"))
    )


def verify_bundle(directory, progress=None):
    directory = Path(directory)
    manifest = load_manifest(directory)

    for role, entry in manifest["payloads"].items():
        path = regular_file(directory / entry["file"])

        require(
            path.stat().st_size == entry["bytes"],
            f"Payload size mismatch: {role}",
        )

        actual = sha256_file(path, progress)

        require(
            actual == entry["sha256"],
            f"Payload checksum mismatch: {role}",
        )

    return manifest


def deployment_geometry(capacity, sector_size=512):
    require(
        type(capacity) is int,
        "Invalid device capacity",
    )

    require(
        sector_size == 512,
        "Unqualified logical sector size",
    )

    require(
        capacity >= MIN_TARGET_BYTES,
        "Target is smaller than 2 GB",
    )

    require(
        capacity % sector_size == 0,
        "Unaligned device capacity",
    )

    alignment = MIB // sector_size
    sectors = capacity // sector_size

    efi_start = alignment
    efi_size = EFI_BYTES // sector_size

    system_start = efi_start + efi_size
    system_size = SYSTEM_BYTES // sector_size

    data_start = system_start + system_size

    # Leave an aligned tail for the backup GPT.
    end = ((sectors - 33) // alignment) * alignment

    require(end > data_start, "Insufficient data space")

    return {
        "sector_size": sector_size,
        "capacity_bytes": capacity,
        "partitions": [
            {
                "role": "efi",
                "start": efi_start,
                "sectors": efi_size,
                "filesystem": "fat32",
            },
            {
                "role": "system",
                "start": system_start,
                "sectors": system_size,
                "filesystem": "ext4",
            },
            {
                "role": "data",
                "start": data_start,
                "sectors": end - data_start,
                "filesystem": "ext4",
            },
        ],
    }
