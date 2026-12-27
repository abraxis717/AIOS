#!/usr/bin/env python3
"""Build a verified deployment bundle from an AIOS release ISO."""

import argparse
import hashlib
import json
import re
import subprocess
import sys
import time

from pathlib import Path

from bundle import (
    verify_bundle,
    regular_file,
    sha256_file,
    validate_target,
)

from controller import TransferProgress
from provenance import verify_provenance, verify_target


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def stage(number, total, message):
    print(
        f"\n[{number}/{total}] {message}",
        flush=True,
    )


def checksum_for(directory, filename):
    checksum_file = regular_file(
        directory / "SHA256SUMS"
    )

    matches = []

    for line in checksum_file.read_text().splitlines():
        fields = line.split(maxsplit=1)

        if len(fields) != 2:
            continue

        digest, name = fields

        if name.lstrip("*") == filename:
            matches.append(digest)

    require(
        len(matches) == 1,
        "Missing or ambiguous ISO checksum",
    )

    require(
        re.fullmatch(r"[0-9a-f]{64}", matches[0]),
        "Invalid ISO checksum",
    )

    return matches[0]


def release_metadata(directory):
    directory = Path(directory).resolve()

    images = sorted(directory.glob("*.iso"))

    require(
        len(images) == 1,
        "Expected exactly one release ISO",
    )

    iso = regular_file(images[0])

    match = re.fullmatch(
        r"aios-([0-9]+\.[0-9]+\.[0-9]+)-x86_64\.iso",
        iso.name,
    )

    require(
        match is not None,
        "Unsupported release ISO filename",
    )

    return {
        "iso": iso,
        "version": match.group(1),
        "sha256": checksum_for(
            directory, iso.name
        ),
    }


def verify_with_progress(directory):
    trackers = {}

    def progress(name, completed, total):
        if name not in trackers:
            trackers[name] = TransferProgress(
                total, "VERIFY " + name
            )

        trackers[name].update(completed)

    return verify_bundle(directory, progress)


def build(directory, output, commit, target_plan=None):
    started = time.monotonic()

    require(
        re.fullmatch(r"[0-9a-f]{40}", commit),
        "Invalid source commit",
    )

    output = Path(output).resolve()

    stage(1, 4, "Inspecting release artifacts")

    release = release_metadata(directory)

    provenance = verify_provenance(directory, commit)
    print(f"SOURCE_TREE={provenance['tree']}")
    print("SOURCE_PROVENANCE=PASS")

    target = verify_target(directory, target_plan)
    if target is None:
        print("TARGET=PORTABLE")
    else:
        validate_target(target)
        print(f"TARGET_PLAN={target['plan_digest']}")
        print(f"TARGET_IMAGE={target['image']}")
        print("TARGET_UNKNOWN=" + (",".join(target["unknown"]) or "NONE"))

    print(f"ISO={release['iso']}")
    print(f"VERSION={release['version']}")
    print(f"SOURCE_COMMIT={commit}")

    stage(2, 4, "Verifying source ISO")

    progress = TransferProgress(
        release["iso"].stat().st_size,
        "ISO SHA256",
    )

    actual = sha256_file(
        release["iso"],
        lambda name, done, total:
            progress.update(done),
    )

    require(
        actual == release["sha256"],
        "ISO checksum mismatch",
    )

    stage(3, 4, "Constructing deployment wheel")

    require(
        not output.exists(),
        "Output already exists; choose a new directory",
    )

    compiler = (
        Path(__file__).resolve().parent
        / "compile_iso.py"
    )

    subprocess.run(
        [
            sys.executable,
            "-u",
            str(compiler),
            "--iso", str(release["iso"]),
            "--output", str(output),
            "--version", release["version"],
            "--commit", commit,
            "--sha256", release["sha256"],
            *(("--target", json.dumps(target)) if target else ()),
        ],
        check=True,
    )

    stage(4, 4, "Verifying completed wheel")

    manifest = verify_with_progress(output)

    require(
        manifest["source_commit"] == commit,
        "Bundle source commit mismatch",
    )

    require(
        manifest["version"] == release["version"],
        "Bundle version mismatch",
    )

    require(
        manifest.get("target") == target,
        "Bundle target mismatch",
    )

    receipt = {
        "source_commit": commit,
        "iso_sha256": actual,
        "version": release["version"],
        "bundle": str(output),
        "elapsed_seconds": round(
            time.monotonic() - started, 3
        ),
        "target_plan": target and target["plan_digest"],
        "physical_writes": False,
    }

    print(json.dumps(receipt, indent=2))

    print("WHEEL_BUILD=PASS")
    print("PHYSICAL_WRITES=NONE")


def main():
    parser = argparse.ArgumentParser(
        description="AIOS release wheel builder"
    )

    parser.add_argument(
        "--release-dir",
        type=Path,
        required=True,
    )

    parser.add_argument(
        "--output",
        type=Path,
        required=True,
    )

    parser.add_argument(
        "--commit",
        required=True,
    )

    parser.add_argument(
        "--target-plan",
        type=Path,
        help="refuse an image that does not prove what this plan needs",
    )

    args = parser.parse_args()

    build(
        args.release_dir,
        args.output,
        args.commit,
        args.target_plan,
    )


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(
            f"AIOS BUILD ERROR: {exc}",
            file=sys.stderr,
        )
        sys.exit(1)
