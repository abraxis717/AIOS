#!/usr/bin/env python3
"""Sparse ext4 construction and bounded extent inventory."""

import errno
import hashlib
import os
import stat
import subprocess

from persistence import filesystem_blocks
from transfer import write_all

CHUNK = 4 * 1024**2


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def construct(path, size):
    blocks = filesystem_blocks(0, size, size)

    with open(path, "xb") as f:
        f.truncate(size)

    subprocess.run(
        [
            "mke2fs",
            "-t", "ext4",
            "-F",
            "-m", "0",
            "-b", "4096",
            "-L", "AIOS_PERSIST",
            "-E",
            (
                "nodiscard,"
                "lazy_itable_init=1,"
                "lazy_journal_init=0"
            ),
            str(path),
            str(blocks),
        ],
        check=True,
    )

    require(
        os.stat(path).st_size == size,
        "Filesystem image size mismatch",
    )

    subprocess.run(
        ["e2fsck", "-fn", str(path)],
        check=True,
    )


def inventory(fd):
    info = os.fstat(fd)

    require(
        stat.S_ISREG(info.st_mode),
        "Extent source must be a regular file",
    )

    size = info.st_size
    cursor = 0
    extents = []

    while cursor < size:
        try:
            start = os.lseek(
                fd, cursor, os.SEEK_DATA
            )
        except OSError as exc:
            if exc.errno == errno.ENXIO:
                break
            raise

        end = min(
            os.lseek(fd, start, os.SEEK_HOLE),
            size,
        )

        require(
            cursor <= start < end <= size,
            "Invalid sparse extent",
        )

        extents.append((start, end - start))
        cursor = end

    return extents


def copy_fixture(
    source_fd,
    target_fd,
    offset,
    capacity,
):
    """Copy extents into a zero-initialized regular fixture.

    Not a physical deployment implementation.
    """

    source = os.fstat(source_fd)
    target = os.fstat(target_fd)

    require(
        stat.S_ISREG(source.st_mode),
        "Invalid source",
    )

    require(
        stat.S_ISREG(target.st_mode),
        "Physical targets are disabled",
    )

    require(
        target.st_size == capacity,
        "Target capacity mismatch",
    )

    require(
        offset >= 0
        and offset + source.st_size <= capacity,
        "Persistence region exceeds target",
    )

    require(
        (source.st_dev, source.st_ino)
        != (target.st_dev, target.st_ino),
        "Source and target alias",
    )

    extents = inventory(source_fd)

    # This qualification backend requires a genuinely
    # zero-initialized destination region.
    checked = 0

    while checked < source.st_size:
        data = os.pread(
            target_fd,
            min(CHUNK, source.st_size - checked),
            offset + checked,
        )

        require(data, "Unexpected target EOF")

        require(
            data.count(0) == len(data),
            "Destination is not zero-initialized",
        )

        checked += len(data)

    written = 0

    for start, length in extents:
        completed = 0

        while completed < length:
            data = os.pread(
                source_fd,
                min(CHUNK, length - completed),
                start + completed,
            )

            require(data, "Unexpected source EOF")

            write_all(
                target_fd,
                data,
                offset + start + completed,
            )

            completed += len(data)
            written += len(data)

    os.fsync(target_fd)

    # Exact logical parity, including sparse holes.
    checked = 0

    while checked < source.st_size:
        count = min(
            CHUNK, source.st_size - checked
        )

        expected = os.pread(
            source_fd, count, checked
        )

        actual = os.pread(
            target_fd, count, offset + checked
        )

        require(
            len(expected) == count
            and expected == actual,
            "Sparse transfer readback mismatch",
        )

        checked += count

    return written
