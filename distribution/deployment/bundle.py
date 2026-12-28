"""AIOS portable release bundle validation.

This module never opens or modifies block devices.
"""

from __future__ import annotations

import hashlib
import json
import re
import stat
from dataclasses import dataclass
from pathlib import Path

MIB = 1024 * 1024
SECTOR_SIZES = (512,)               # qualified logical sector sizes
GPT_TAIL_SECTORS = 33               # the backup table and its header
MIN_DATA_BYTES = 64 * MIB           # what persistence.py takes at least


@dataclass(frozen=True)
class Layout:
    """The partitions that a manifest schema stands for. Everything else that needs a size or an
    offset asks here. A manifest repeats the sizes, and is refused if they are others."""

    schema: int
    efi_bytes: int
    system_bytes: int
    minimum_target_bytes: int

    @property
    def payloads(self):
        return {
            "efi": ("EFI.img", self.efi_bytes),
            "system": ("SYSTEM.img", self.system_bytes),
        }


# The schema is a version of the layout only. The release, a target plan and an inventory have
# versions of their own. A bundle keeps the layout it was made with; nothing converts one.
LAYOUTS = {
    1: Layout(1, 200 * MIB, 1024 * MIB, 2_000_000_000),
    2: Layout(2, 200 * MIB, 1536 * MIB, 2_000_000_000),
}
CURRENT_SCHEMA = 2
SMALLEST_TARGET_BYTES = min(l.minimum_target_bytes for l in LAYOUTS.values())

HASH_RE = re.compile(r"[0-9a-f]{64}")
COMMIT_RE = re.compile(r"[0-9a-f]{40}")
TARGET_NAME_RE = re.compile(r"[a-z0-9][a-z0-9_.+-]{0,63}")
VERSION_RE = re.compile(r"[0-9]+\.[0-9]+\.[0-9]+")


class BundleError(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise BundleError(message)


def layout_of(schema):
    require(
        type(schema) is int and schema in LAYOUTS,
        "Unsupported manifest schema",
    )
    return LAYOUTS[schema]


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

    layout = layout_of(manifest.get("schema"))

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

    # The first schema let a manifest ask for more; later ones only repeat what the layout has.
    minimum = manifest.get("minimum_target_bytes")
    require(
        type(minimum) is int
        and (
            minimum >= layout.minimum_target_bytes
            if layout.schema == 1
            else minimum == layout.minimum_target_bytes
        ),
        "Invalid minimum target capacity",
    )

    payloads = manifest.get("payloads")

    require(
        isinstance(payloads, dict)
        and set(payloads) == set(layout.payloads),
        "Invalid payload inventory",
    )

    for role, (filename, size) in layout.payloads.items():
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
        validate_target(manifest["target"], layout.schema)

    return manifest


def validate_target(target, schema=CURRENT_SCHEMA):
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

    # "compatible" was an image with the packages of the plan and another plan inside. Bundles that
    # say so stay valid, and no new one does (provenance.verify_target).
    require(
        target.get("image") == "built-for-plan"
        or schema == 1 and target.get("image") == "compatible",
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


def check_sums(directory, manifest):
    """SHA256SUMS has to name exactly the files of the bundle, with the digests that they have."""
    path = directory / "SHA256SUMS"

    if manifest["schema"] == 1 and not path.exists() and not path.is_symlink():
        return                      # was never asked for

    regular_file(path)
    require(path.stat().st_size <= 65536, "Checksum list exceeds size limit")

    wanted = {
        entry["file"]: entry["sha256"]
        for entry in manifest["payloads"].values()
    }
    wanted["manifest.json"] = sha256_file(directory / "manifest.json")

    listed = [
        line.split(maxsplit=1)
        for line in path.read_text(encoding="utf-8").splitlines()
    ]

    require(
        len(listed) == len(wanted)
        and all(len(fields) == 2 for fields in listed)
        and {name.lstrip("*"): digest for digest, name in listed} == wanted,
        "Checksum list does not fit the manifest",
    )


def verify_bundle(directory, progress=None):
    directory = Path(directory)
    manifest = load_manifest(directory)
    check_sums(directory, manifest)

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


def deployment_geometry(capacity, schema, sector_size=512):
    """Where the partitions of a layout are on a medium. The schema has no default: whoever
    writes a bundle passes the one of its manifest."""
    layout = layout_of(schema)

    require(
        type(capacity) is int and capacity < 2**63,
        "Invalid device capacity",
    )

    require(
        type(sector_size) is int and sector_size in SECTOR_SIZES,
        "Unqualified logical sector size",
    )

    require(
        capacity >= layout.minimum_target_bytes,
        "Target is smaller than 2 GB",
    )

    require(
        capacity % sector_size == 0,
        "Unaligned device capacity",
    )

    alignment = MIB // sector_size
    sectors = capacity // sector_size

    efi_start = alignment
    efi_size = layout.efi_bytes // sector_size

    system_start = efi_start + efi_size
    system_size = layout.system_bytes // sector_size

    data_start = system_start + system_size

    # Leave an aligned tail for the backup GPT.
    end = ((sectors - GPT_TAIL_SECTORS) // alignment) * alignment

    require(
        end - data_start >= MIN_DATA_BYTES // sector_size,
        "Insufficient data space",
    )

    return {
        "manifest_schema": schema,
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
