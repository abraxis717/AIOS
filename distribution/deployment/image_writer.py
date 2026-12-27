#!/usr/bin/env python3
"""Construct and verify an AIOS GPT disk image.

This backend deliberately supports ordinary files only.
It must never open a physical block device.
"""

import argparse
import hashlib
import json
import os
import shutil
import stat
import subprocess
import tempfile
from pathlib import Path

from bundle import verify_bundle, deployment_geometry
from controller import TransferProgress

SECTOR = 512
ALIGN = 2048
EFI_BYTES = 200 * 1024**2
SYSTEM_BYTES = 1024 * 1024**2

EFI_TYPE = "C12A7328-F81F-11D2-BA4B-00A0C93EC93B"
LINUX_TYPE = "0FC63DAF-8483-4772-8E79-3D69D8477DE4"

CHUNK = 4 * 1024**2


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(*args, input_text=None, capture=False):
    args = [str(x) for x in args]

    print("+", " ".join(args), flush=True)

    return subprocess.run(
        args,
        input=input_text,
        text=True,
        check=True,
        stdout=subprocess.PIPE if capture else None,
    ).stdout


def geometry(capacity):
    """Translate the authoritative bundle geometry into GPT fields."""

    plan = deployment_geometry(capacity, SECTOR)

    names = {
        "efi": "AIOS_EFI",
        "system": "AIOS_SYSTEM",
        "data": "AIOS_DATA",
    }

    types = {
        "efi": EFI_TYPE,
        "system": LINUX_TYPE,
        "data": LINUX_TYPE,
    }

    return [
        {
            "name": names[p["role"]],
            "start": p["start"],
            "size": p["sectors"],
            "type": types[p["role"]],
        }
        for p in plan["partitions"]
    ]


def regular(path):
    require(
        stat.S_ISREG(path.lstat().st_mode),
        f"Not an ordinary file: {path}",
    )


def gpt_script(parts):
    lines = ["label: gpt", "unit: sectors", ""]

    for p in parts:
        lines.append(
            f"start={p['start']}, "
            f"size={p['size']}, "
            f"type={p['type']}, "
            f'name="{p["name"]}"'
        )

    return "\n".join(lines) + "\n"


def verify_geometry(image, expected):
    regular(image)

    result = json.loads(
        run("sfdisk", "--json", image, capture=True)
    )["partitiontable"]

    require(result["label"] == "gpt", "Not GPT")

    require(
        result["sectorsize"] == SECTOR,
        "Unexpected sector size",
    )

    observed = result["partitions"]

    require(
        len(observed) == len(expected),
        "Partition count mismatch",
    )

    for actual, wanted in zip(observed, expected):
        for key in ("start", "size", "name"):
            require(
                actual[key] == wanted[key],
                f"Partition {key} mismatch",
            )

        require(
            actual["type"].upper() == wanted["type"],
            "Partition type mismatch",
        )


def copy_region(source, image, partition):
    regular(source)
    regular(image)

    size = partition["size"] * SECTOR

    require(
        source.stat().st_size == size,
        "Payload size mismatch",
    )

    offset = partition["start"] * SECTOR

    require(
        offset + size <= image.stat().st_size,
        "Partition exceeds image capacity",
    )

    progress = TransferProgress(
        size, "WRITE " + partition["name"]
    )

    expected = hashlib.sha256()
    completed = 0

    with source.open("rb") as src:
        with image.open("r+b") as dst:
            dst.seek(offset)

            while completed < size:
                data = src.read(
                    min(CHUNK, size - completed)
                )

                require(data, "Unexpected source EOF")

                written = dst.write(data)

                require(
                    written == len(data),
                    "Short write",
                )

                expected.update(data)
                completed += written
                progress.update(completed)

            dst.flush()
            os.fsync(dst.fileno())

    return expected.hexdigest()


def verify_region(image, partition, expected):
    regular(image)

    size = partition["size"] * SECTOR
    offset = partition["start"] * SECTOR

    progress = TransferProgress(
        size, "VERIFY " + partition["name"]
    )

    digest = hashlib.sha256()
    completed = 0

    with image.open("rb") as f:
        f.seek(offset)

        while completed < size:
            data = f.read(
                min(CHUNK, size - completed)
            )

            require(data, "Unexpected image EOF")

            digest.update(data)
            completed += len(data)
            progress.update(completed)

    require(
        digest.hexdigest() == expected,
        "Partition readback mismatch",
    )

    print(
        f"{partition['name']}_SHA256={expected}",
        flush=True,
    )


def construct(bundle, output, capacity):
    bundle = Path(bundle).resolve()
    output = Path(output).absolute()

    require(
        not os.path.lexists(output),
        "Output already exists",
    )

    verify_bundle(bundle)

    manifest = json.loads(
        (bundle / "manifest.json").read_text()
    )

    require(
        capacity >= manifest["minimum_target_bytes"],
        "Capacity below bundle minimum",
    )

    parts = geometry(capacity)

    output.parent.mkdir(parents=True, exist_ok=True)

    require(
        shutil.disk_usage(output.parent).free
        >= capacity + parts[2]["size"] * SECTOR
        + 64 * 1024**2,
        "Insufficient construction storage",
    )

    with tempfile.TemporaryDirectory(
        prefix=".aios-image-",
        dir=output.parent,
    ) as directory:

        work = Path(directory)
        image = work / "disk.img"
        data = work / "data.img"

        with image.open("xb") as f:
            f.truncate(capacity)

        regular(image)

        run(
            "sfdisk",
            "--no-reread",
            "--no-tell-kernel",
            image,
            input_text=gpt_script(parts),
        )

        verify_geometry(image, parts)

        print("GPT_GEOMETRY=PASS", flush=True)

        with data.open("xb") as f:
            f.truncate(parts[2]["size"] * SECTOR)

        run(
            "mkfs.ext4", "-F",
            "-m", "0",
            "-L", "AIOS_PERSIST",
            "-E",
            "nodiscard,lazy_itable_init=0,lazy_journal_init=0",
            data,
        )

        run("e2fsck", "-fn", data)

        sources = [
            bundle / "EFI.img",
            bundle / "SYSTEM.img",
            data,
        ]

        for i, (source, partition) in enumerate(
            zip(sources, parts)
        ):
            digest = copy_region(
                source, image, partition
            )

            if i < 2:
                role = ("efi", "system")[i]

                require(
                    digest
                    == manifest["payloads"][role]["sha256"],
                    "Source payload changed",
                )

            verify_region(image, partition, digest)

        verify_geometry(image, parts)

        run("sfdisk", "--verify", image)

        # Publish without replacing an existing destination.
        os.link(image, output)

    print("GPT_READBACK=PASS")
    print("EFI_READBACK=PASS")
    print("SYSTEM_READBACK=PASS")
    print("DATA_READBACK=PASS")
    print("IMAGE_WRITER=PASS")
    print("PHYSICAL_WRITES=NONE")


def main():
    parser = argparse.ArgumentParser()

    parser.add_argument("--bundle", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--capacity", type=int, required=True)

    args = parser.parse_args()

    construct(args.bundle, args.output, args.capacity)


if __name__ == "__main__":
    main()
