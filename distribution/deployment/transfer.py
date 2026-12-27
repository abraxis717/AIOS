#!/usr/bin/env python3
"""Bounded descriptor-based deployment transfers."""

import hashlib
import os
import stat

from controller import TransferProgress

CHUNK = 4 * 1024**2


class TransferError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise TransferError(message)


def open_payload(path, expected_size):
    fd = os.open(
        path,
        os.O_RDONLY | os.O_NOFOLLOW | os.O_CLOEXEC,
    )

    try:
        info = os.fstat(fd)

        require(
            stat.S_ISREG(info.st_mode),
            "Payload is not a regular file",
        )

        require(
            info.st_size == expected_size,
            "Payload size mismatch",
        )

        return fd

    except BaseException:
        os.close(fd)
        raise


def open_block_exclusive(path, expected_rdev):
    """Acquire an exclusive Linux block-device descriptor."""

    fd = os.open(
        path,
        os.O_RDWR
        | os.O_EXCL
        | os.O_NOFOLLOW
        | os.O_CLOEXEC,
    )

    try:
        info = os.fstat(fd)

        require(
            stat.S_ISBLK(info.st_mode),
            "Target is not a block device",
        )

        require(
            info.st_rdev == expected_rdev,
            "Block device identity changed",
        )

        return fd

    except BaseException:
        os.close(fd)
        raise


def validate_region(offset, size, capacity):
    require(
        all(type(x) is int for x in (
            offset, size, capacity
        )),
        "Invalid region type",
    )

    require(
        offset >= 0 and size > 0 and capacity > 0,
        "Invalid region dimensions",
    )

    require(
        offset % 512 == 0 and size % 512 == 0,
        "Unaligned transfer region",
    )

    require(
        offset + size <= capacity,
        "Transfer exceeds target boundary",
    )


def write_all(fd, data, offset):
    view = memoryview(data)

    while view:
        count = os.pwrite(fd, view, offset)

        require(count > 0, "Incomplete write")

        offset += count
        view = view[count:]


def hash_region(fd, offset, size, label):
    digest = hashlib.sha256()
    completed = 0

    progress = TransferProgress(size, label)

    while completed < size:
        data = os.pread(
            fd,
            min(CHUNK, size - completed),
            offset + completed,
        )

        require(data, "Unexpected read EOF")

        digest.update(data)
        completed += len(data)

        progress.update(completed)

    return digest.hexdigest()


def transfer(
    source_fd,
    target_fd,
    offset,
    size,
    capacity,
    expected_sha256,
    label="PAYLOAD",
):
    validate_region(offset, size, capacity)

    source_info = os.fstat(source_fd)
    target_info = os.fstat(target_fd)

    require(
        stat.S_ISREG(source_info.st_mode),
        "Invalid payload descriptor",
    )

    require(
        source_info.st_size == size,
        "Payload size changed",
    )

    require(
        stat.S_ISREG(target_info.st_mode)
        or stat.S_ISBLK(target_info.st_mode),
        "Invalid target descriptor",
    )

    if stat.S_ISREG(target_info.st_mode):
        require(
            target_info.st_size == capacity,
            "Target capacity changed",
        )

    require(
        (source_info.st_dev, source_info.st_ino)
        != (target_info.st_dev, target_info.st_ino),
        "Source and target alias",
    )

    # Verify the source before writing anything.
    before = hash_region(
        source_fd, 0, size, "SOURCE " + label
    )

    require(
        before == expected_sha256,
        "Source digest mismatch",
    )

    completed = 0
    digest = hashlib.sha256()

    progress = TransferProgress(
        size, "WRITE " + label
    )

    while completed < size:
        data = os.pread(
            source_fd,
            min(CHUNK, size - completed),
            completed,
        )

        require(data, "Unexpected source EOF")

        write_all(
            target_fd,
            data,
            offset + completed,
        )

        digest.update(data)
        completed += len(data)

        progress.update(completed)

    os.fsync(target_fd)

    require(
        digest.hexdigest() == expected_sha256,
        "Source changed during transfer",
    )

    observed = hash_region(
        target_fd,
        offset,
        size,
        "VERIFY " + label,
    )

    require(
        observed == expected_sha256,
        "Target readback mismatch",
    )

    return observed
