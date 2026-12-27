#!/usr/bin/env python3
"""Linux kernel-bound block-device identity."""

import fcntl
import os
import stat
import struct
from dataclasses import dataclass

from controller import Target, validate_authorization
from linux_adapter import discover

BLKROGET = 0x125E
BLKSSZGET = 0x1268
BLKGETSIZE64 = 0x80081272
BLKGETDISKSEQ = 0x80081280


class DeviceError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise DeviceError(message)


@dataclass(frozen=True)
class KernelIdentity:
    major: int
    minor: int
    capacity: int
    sector_size: int
    read_only: bool
    disk_sequence: int


def ioctl_value(fd, request, fmt):
    buffer = bytearray(struct.calcsize(fmt))

    fcntl.ioctl(fd, request, buffer, True)

    return struct.unpack(fmt, buffer)[0]


def inspect_descriptor(fd):
    info = os.fstat(fd)

    require(
        stat.S_ISBLK(info.st_mode),
        "Descriptor is not a block device",
    )

    identity = KernelIdentity(
        major=os.major(info.st_rdev),
        minor=os.minor(info.st_rdev),
        capacity=ioctl_value(
            fd, BLKGETSIZE64, "=Q"
        ),
        sector_size=ioctl_value(
            fd, BLKSSZGET, "=I"
        ),
        read_only=bool(ioctl_value(
            fd, BLKROGET, "=I"
        )),
        disk_sequence=ioctl_value(
            fd, BLKGETDISKSEQ, "=Q"
        ),
    )

    require(
        identity.capacity > 0,
        "Kernel reports zero capacity",
    )

    require(
        identity.sector_size > 0,
        "Invalid kernel sector size",
    )

    require(
        identity.disk_sequence > 0,
        "Invalid kernel disk sequence",
    )

    return identity


def inspect_path(path):
    fd = os.open(
        path,
        os.O_RDONLY
        | os.O_NOFOLLOW
        | os.O_CLOEXEC,
    )

    try:
        return inspect_descriptor(fd)
    finally:
        os.close(fd)


def validate_kernel_identity(
    expected,
    observed,
    target,
):
    require(
        expected == observed,
        "Kernel device identity changed",
    )

    require(
        observed.capacity == target.capacity,
        "Kernel capacity differs from plan",
    )

    require(
        observed.sector_size == target.sector_size,
        "Kernel sector size differs from plan",
    )

    require(
        not observed.read_only,
        "Kernel reports read-only target",
    )

    return True


def rediscover_target(device):
    matches = [
        record for record in discover()
        if record["target"]["device"] == device
    ]

    require(
        len(matches) == 1,
        "Target not uniquely rediscovered",
    )

    record = matches[0]

    require(
        record["eligible"],
        "Target excluded: "
        + "; ".join(record["reasons"]),
    )

    return Target(**record["target"])


def acquire_exclusive(plan, phrase, expected):
    """Acquire, revalidate and return an exclusive descriptor.

    This function performs no writes. The caller owns the
    descriptor and must close it.
    """

    original = Target(**plan["target"])

    observed = rediscover_target(original.device)

    validate_authorization(
        plan, phrase, observed
    )

    validate_kernel_identity(
        expected,
        inspect_path(original.device),
        observed,
    )

    fd = os.open(
        original.device,
        os.O_RDWR
        | os.O_EXCL
        | os.O_NOFOLLOW
        | os.O_CLOEXEC,
    )

    try:
        actual = inspect_descriptor(fd)

        validate_kernel_identity(
            expected, actual, observed
        )

        final = rediscover_target(original.device)

        validate_authorization(
            plan, phrase, final
        )

        validate_kernel_identity(
            expected,
            inspect_descriptor(fd),
            final,
        )

        return fd

    except BaseException:
        os.close(fd)
        raise
