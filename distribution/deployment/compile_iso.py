#!/usr/bin/env python3
"""Construct a partitioned AIOS deployment bundle from an Archiso ISO."""

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import tempfile
import uuid
from pathlib import Path

from bundle import CURRENT_SCHEMA, LAYOUTS

LAYOUT = LAYOUTS[CURRENT_SCHEMA]        # new bundles have no other


def stage(message):
    print(f"\n[AIOS COMPILER] {message}", flush=True)


def run(*args, capture=False):
    args = [str(x) for x in args]
    print("+", " ".join(args), flush=True)
    return subprocess.run(
        args, check=True, text=True,
        stdout=subprocess.PIPE if capture else None,
    ).stdout


def digest(path, algorithm="sha256"):
    h = hashlib.new(algorithm)
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(4 * 1024**2), b""):
            h.update(chunk)
    return h.hexdigest()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def make_image(path, size):
    with path.open("xb") as f:
        f.truncate(size)


def extract_iso(iso, work):
    tree = work / "iso"
    boot = work / "boot-images"
    tree.mkdir()
    boot.mkdir()

    run(
        "xorriso", "-osirrox", "on",
        "-indev", iso,
        "-extract", "/", tree,
    )

    run(
        "xorriso", "-osirrox", "on",
        "-indev", iso,
        "-extract_boot_images", boot,
    )
    return tree, boot


def extract_efi(tree, boot, destination):
    destination.mkdir()

    # Prefer the actual El Torito UEFI filesystem.
    for candidate in sorted(boot.rglob("*")):
        if not candidate.is_file():
            continue

        probe = subprocess.run(
            ["mdir", "-i", str(candidate), "::/loader/entries"],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )

        if probe.returncode == 0:
            run(
                "mcopy", "-s", "-i", candidate,
                "::*", destination,
            )
            return

    # Some ISO layouts expose the EFI tree directly.
    for name in ("EFI", "loader"):
        source = tree / name
        require(source.is_dir(), f"Missing ISO directory: {name}")
        shutil.copytree(source, destination / name)

    source = tree / "aios" / "boot"
    require(source.is_dir(), "Missing ISO boot assets")
    shutil.copytree(source, destination / "aios" / "boot")


def prepare_system(tree, destination):
    source = tree / "aios" / "x86_64"
    squash = source / "airootfs.sfs"
    checksum = source / "airootfs.sha512"

    require(squash.is_file(), "Missing airootfs.sfs")
    require(checksum.is_file(), "Missing airootfs.sha512")

    expected = checksum.read_text().split()[0].lower()

    require(
        re.fullmatch(r"[0-9a-f]{128}", expected),
        "Invalid SquashFS checksum",
    )
    require(
        digest(squash, "sha512") == expected,
        "SquashFS checksum mismatch",
    )

    run("unsquashfs", "-s", squash)

    target = destination / "aios" / "x86_64"
    target.mkdir(parents=True)

    shutil.copy2(squash, target / squash.name)
    shutil.copy2(checksum, target / checksum.name)

    return expected


def resolve_fat_path(root, relative):
    """Resolve a FAT path without imposing POSIX case sensitivity."""
    current = root

    for part in Path(relative.lstrip("/")).parts:
        require(part not in (".", ".."), "Unsafe EFI path")
        require(current.is_dir(), f"Missing EFI directory: {current}")

        matches = [
            child for child in current.iterdir()
            if child.name.casefold() == part.casefold()
        ]

        require(
            len(matches) == 1,
            f"Missing or ambiguous EFI path: {relative}",
        )

        current = matches[0]

    return current


def validate_efi_x64(path):
    """Verify PE signature and x86-64 machine architecture."""
    import struct

    require(path.is_file(), f"Missing EFI executable: {path}")

    with path.open("rb") as f:
        header = f.read(64)

        require(
            len(header) == 64 and header[:2] == b"MZ",
            f"Invalid DOS header: {path}",
        )

        offset = struct.unpack_from("<I", header, 60)[0]

        require(
            64 <= offset <= path.stat().st_size - 24,
            f"Invalid PE header offset: {path}",
        )

        f.seek(offset)
        pe = f.read(24)

        require(pe[:4] == bytes.fromhex("50450000"), "Invalid PE signature: " + pe[:4].hex())

        machine = struct.unpack_from("<H", pe, 4)[0]

        require(machine == 0x8664, "EFI executable is not x86-64")

    print(f"EFI_FALLBACK_PATH={path}", flush=True)
    print("EFI_X64_EXECUTABLE=PASS", flush=True)


def bind_entries(efi, system_uuid):
    entries = sorted((efi / "loader" / "entries").glob("*.conf"))
    require(entries, "No systemd-boot entries found")

    for entry in entries:
        text = entry.read_text()

        text, count = re.subn(
            r"\barchisosearchuuid=\S+",
            f"archisodevice=/dev/disk/by-uuid/{system_uuid}",
            text,
        )

        require(count == 1, f"Unexpected boot binding: {entry.name}")

        for line in text.splitlines():
            if line.startswith(("linux ", "initrd ")):
                asset = line.split(maxsplit=1)[1]
                require(
                    (efi / asset.lstrip("/")).is_file(),
                    f"Missing EFI boot asset: {asset}",
                )

        entry.write_text(text)
        print(f"BOUND={entry.name}", flush=True)

    fallback = resolve_fat_path(efi, "EFI/BOOT/BOOTX64.EFI")
    validate_efi_x64(fallback)

    return len(entries)


def free_bytes(header):
    """What is left in an ext4 filesystem after its own tables and the files, by dumpe2fs -h."""
    value = {}
    for name in ("Free blocks", "Block size", "Reserved block count"):
        found = re.findall(rf"^{name}:\s+([0-9]+)$", header, re.M)
        require(len(found) == 1, f"dumpe2fs does not say: {name}")
        value[name] = int(found[0])
    return (value["Free blocks"] - value["Reserved block count"]) * value["Block size"]


def compile_iso(iso, output, version, commit, expected, target=None):
    require(iso.is_file(), "ISO does not exist")
    require(not output.exists(), "Output already exists")

    stage("Verifying canonical ISO")
    require(digest(iso) == expected, "ISO SHA256 mismatch")

    output.parent.mkdir(parents=True, exist_ok=True)

    require(
        shutil.disk_usage(output.parent).free >= 6 * 1024**3,
        "At least 6 GiB free construction space required",
    )

    with tempfile.TemporaryDirectory(
        prefix=".aios-compile-", dir=output.parent
    ) as directory:

        work = Path(directory)

        stage("Extracting canonical ISO and UEFI boot image")
        tree, boot = extract_iso(iso, work)

        efi = work / "efi-tree"
        system = work / "system-tree"

        stage("Preparing filesystem payloads")
        extract_efi(tree, boot, efi)
        squash_hash = prepare_system(tree, system)

        system_uuid = str(uuid.uuid4())
        entry_count = bind_entries(efi, system_uuid)

        stage("Constructing FAT32 EFI filesystem")
        efi_image = work / "EFI.img"
        make_image(efi_image, LAYOUT.efi_bytes)

        run("mkfs.fat", "-F", "32", "-n", "AIOS_EFI", efi_image)

        for child in sorted(efi.iterdir()):
            run("mcopy", "-s", "-i", efi_image, child, "::/")

        run("fsck.fat", "-n", efi_image)

        stage("Constructing ext4 system filesystem")
        payload = sum(p.stat().st_size for p in system.rglob("*") if p.is_file())
        require(
            payload < LAYOUT.system_bytes,
            f"The system of this image does not fit: it has {payload} bytes, "
            f"the partition {LAYOUT.system_bytes}",
        )
        system_image = work / "SYSTEM.img"
        make_image(system_image, LAYOUT.system_bytes)

        try:
            run(
                "mkfs.ext4", "-F", "-m", "0",
                # It holds a few files. The usual table for 65536 takes 16 MiB of the partition.
                "-N", "1024",
                "-L", "AIOS_SYSTEM",
                "-U", system_uuid,
                "-E", "lazy_itable_init=0,lazy_journal_init=0",
                "-d", system, system_image,
            )
        except subprocess.CalledProcessError as error:
            raise RuntimeError(
                f"The system filesystem was not made: the system of this image has {payload} bytes, "
                f"the partition {LAYOUT.system_bytes} with what the filesystem itself needs"
            ) from error

        run("e2fsck", "-fn", system_image)

        stage("Verifying filesystem readback")

        readback = work / "readback.sfs"

        run(
            "debugfs", "-R",
            f"dump /aios/x86_64/airootfs.sfs {readback}",
            system_image,
        )

        require(
            digest(readback, "sha512") == squash_hash,
            "System filesystem readback mismatch",
        )

        header = run("dumpe2fs", "-h", system_image, capture=True)

        require(system_uuid in header, "System UUID mismatch")

        slack = free_bytes(header)

        efi_readback = work / "efi-readback"
        efi_readback.mkdir()

        run(
            "mcopy", "-s", "-i", efi_image,
            "::*", efi_readback,
        )

        for source in efi.rglob("*"):
            if source.is_file():
                relative = source.relative_to(efi)
                written = resolve_fat_path(efi_readback, str(relative))

                require(
                    written.is_file() and digest(source) == digest(written),
                    f"EFI readback mismatch: {relative}",
                )

        stage("Assembling verified deployment bundle")

        assembler = Path(__file__).with_name("assemble.py")

        run(
            "python3", assembler,
            "--efi", efi_image,
            "--system", system_image,
            "--output", output,
            "--version", version,
            "--commit", commit,
            *(("--target", target) if target else ()),
        )

        print(f"SYSTEM_UUID={system_uuid}")
        print(f"BOOT_ENTRIES={entry_count}")
        print(f"SQUASHFS_SHA512={squash_hash}")
        print(f"LAYOUT_SCHEMA={LAYOUT.schema}")
        print(f"SYSTEM_PARTITION_BYTES={LAYOUT.system_bytes}")
        print(f"SYSTEM_PAYLOAD_BYTES={payload}")
        print(f"SYSTEM_FREE_BYTES={slack}")
        print("EFI_FILESYSTEM=PASS")
        print("SYSTEM_FILESYSTEM=PASS")
        print("EFI_READBACK=PASS")
        print("SYSTEM_READBACK=PASS")
        print("ISO_COMPILER=PASS")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--iso", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument("--commit", required=True)
    parser.add_argument("--sha256", required=True)
    parser.add_argument("--target")
    args = parser.parse_args()

    compile_iso(
        args.iso.resolve(),
        args.output.resolve(),
        args.version,
        args.commit,
        args.sha256,
        args.target,
    )


if __name__ == "__main__":
    main()
