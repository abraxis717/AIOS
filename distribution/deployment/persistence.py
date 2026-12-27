#!/usr/bin/env python3
"""Offset-bounded ext4 provisioning for deployment fixtures."""

import os
import stat
import struct
import subprocess

from transfer import validate_region

BLOCK_SIZE = 4096
LABEL = "AIOS_PERSIST"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def filesystem_blocks(offset, size, capacity):
    validate_region(offset, size, capacity)

    require(
        offset % BLOCK_SIZE == 0,
        "Filesystem offset is not block aligned",
    )

    require(
        size % BLOCK_SIZE == 0,
        "Filesystem size is not block aligned",
    )

    require(
        size >= 64 * 1024**2,
        "Persistence filesystem too small",
    )

    return size // BLOCK_SIZE


def formatter_command(fd, offset, size, capacity):
    blocks = filesystem_blocks(
        offset, size, capacity
    )

    return [
        "mke2fs",
        "-t", "ext4",
        "-F",
        "-m", "0",
        "-b", str(BLOCK_SIZE),
        "-L", LABEL,
        "-E",
        (
            f"offset={offset},"
            "nodiscard,"
            "lazy_itable_init=1,"
            "lazy_journal_init=0"
        ),
        f"/proc/self/fd/{fd}",
        str(blocks),
    ]


def inspect_superblock(fd, offset):
    data = os.pread(
        fd, 1024, offset + 1024
    )

    require(
        len(data) == 1024,
        "Incomplete ext4 superblock",
    )

    require(
        struct.unpack_from("<H", data, 56)[0]
        == 0xef53,
        "Invalid ext4 magic",
    )

    blocks_lo = struct.unpack_from(
        "<I", data, 4
    )[0]

    blocks_hi = struct.unpack_from(
        "<I", data, 336
    )[0]

    log_block_size = struct.unpack_from(
        "<I", data, 24
    )[0]

    label = data[120:136].split(
        bytes(1), 1
    )[0].decode("ascii")

    return {
        "label": label,
        "blocks": blocks_lo | (blocks_hi << 32),
        "block_size": 1024 << log_block_size,
        "uuid_hex": data[104:120].hex(),
    }


def provision_fixture(fd, offset, size, capacity):
    info = os.fstat(fd)

    require(
        stat.S_ISREG(info.st_mode),
        "Physical persistence writes are disabled",
    )

    require(
        info.st_size == capacity,
        "Fixture capacity mismatch",
    )

    command = formatter_command(
        fd, offset, size, capacity
    )

    print(
        f"FORMAT_OFFSET={offset} "
        f"FORMAT_BYTES={size}",
        flush=True,
    )

    subprocess.run(
        command,
        pass_fds=(fd,),
        check=True,
    )

    os.fsync(fd)

    require(
        os.fstat(fd).st_size == capacity,
        "Formatter changed disk capacity",
    )

    observed = inspect_superblock(fd, offset)

    require(
        observed["label"] == LABEL,
        "Persistence label mismatch",
    )

    require(
        observed["blocks"]
        * observed["block_size"] == size,
        "Persistence capacity mismatch",
    )

    return observed
