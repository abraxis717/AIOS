"""Assemble verified filesystem images into an AIOS bundle.

Only regular files are accepted. This tool never writes
to physical block devices.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import sys
import tempfile
import time
from pathlib import Path

from bundle import (
    BundleError,
    MIB,
    CURRENT_SCHEMA,
    layout_of,
    regular_file,
    require,
    validate_manifest,
    verify_bundle,
)


class Progress:
    def __init__(self):
        self.last = 0.0
        self.started = time.monotonic()

    def __call__(self, name, done, total):
        now = time.monotonic()

        if done != total and now - self.last < 0.5:
            return

        self.last = now
        elapsed = max(now - self.started, 0.001)
        percent = 100 * done / max(total, 1)

        print(
            f"{name}: {percent:6.2f}% "
            f"{done / MIB:.1f}/{total / MIB:.1f} MiB "
            f"elapsed={elapsed:.1f}s",
            flush=True,
        )


def copy_payload(source, destination, expected):
    source = regular_file(Path(source))

    require(
        source.stat().st_size == expected,
        f"Unexpected image size: {source}",
    )

    digest = hashlib.sha256()
    done = 0
    progress = Progress()

    with source.open("rb") as src:
        with destination.open("xb") as dst:
            while True:
                chunk = src.read(4 * MIB)

                if not chunk:
                    break

                dst.write(chunk)
                digest.update(chunk)
                done += len(chunk)

                require(
                    done <= expected,
                    f"Image grew during copy: {source}",
                )

                progress(
                    destination.name,
                    done,
                    expected,
                )

            dst.flush()

            import os
            os.fsync(dst.fileno())

    require(done == expected, "Incomplete image copy")

    return digest.hexdigest()


def assemble(
    efi, system, output, version, commit, target=None, schema=CURRENT_SCHEMA
):
    layout = layout_of(schema)
    output = Path(output).absolute()

    require(
        not output.exists() and not output.is_symlink(),
        f"Output already exists: {output}",
    )

    require(
        output.parent.is_dir(),
        "Output parent does not exist",
    )

    inputs = {
        "efi": Path(efi),
        "system": Path(system),
    }

    manifest = {
        "schema": layout.schema,
        "architecture": "x86_64",
        "boot_mode": "uefi",
        "profile": "desktop",
        "version": version,
        "source_commit": commit,
        "minimum_target_bytes": layout.minimum_target_bytes,
        "payloads": {},
    }

    if target is not None:
        manifest["target"] = target

    for role, (filename, size) in layout.payloads.items():
        path = regular_file(inputs[role])

        require(
            path.stat().st_size == size,
            f"Invalid {role} image capacity: layout {layout.schema} "
            f"has {size} bytes",
        )

        manifest["payloads"][role] = {
            "file": filename,
            "bytes": size,
            "sha256": "0" * 64,
        }

    validate_manifest(manifest)

    required = sum(size for _, size in layout.payloads.values())

    require(
        shutil.disk_usage(output.parent).free
        >= required + 64 * MIB,
        "Insufficient bundle assembly space",
    )

    staging = Path(tempfile.mkdtemp(
        prefix=".aios-assembly-",
        dir=output.parent,
    ))

    try:
        for role, entry in manifest["payloads"].items():
            entry["sha256"] = copy_payload(
                inputs[role],
                staging / entry["file"],
                entry["bytes"],
            )

        validate_manifest(manifest)

        (staging / "manifest.json").write_text(
            json.dumps(
                manifest,
                indent=2,
                sort_keys=True,
            ) + "\n",
            encoding="utf-8",
        )

        manifest_hash = hashlib.sha256(
            (staging / "manifest.json").read_bytes()
        ).hexdigest()

        checksums = [
            f"{manifest_hash}  manifest.json"
        ]

        for entry in manifest["payloads"].values():
            checksums.append(
                f"{entry['sha256']}  {entry['file']}"
            )

        (staging / "SHA256SUMS").write_text(
            "\n".join(checksums) + "\n",
            encoding="utf-8",
        )

        print("Verifying assembled bundle", flush=True)

        verify_bundle(staging, Progress())

        require(
            not output.exists()
            and not output.is_symlink(),
            "Output appeared during assembly",
        )

        staging.rename(output)

        print(f"BUNDLE={output}", flush=True)

        return manifest

    except BaseException:
        if staging.exists():
            shutil.rmtree(staging)

        raise


def main():
    parser = argparse.ArgumentParser(
        description=__doc__,
    )

    parser.add_argument("--efi", required=True)
    parser.add_argument("--system", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--target", type=json.loads)
    parser.add_argument(
        "--schema",
        type=int,
        default=CURRENT_SCHEMA,
        help="layout of the images; 1 has a system partition of 1024 MiB",
    )

    args = parser.parse_args()

    try:
        assemble(
            args.efi,
            args.system,
            args.output,
            args.version,
            args.commit,
            args.target,
            args.schema,
        )

    except (BundleError, OSError, ValueError) as exc:
        print(f"ASSEMBLY_FAILED={exc}", file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
