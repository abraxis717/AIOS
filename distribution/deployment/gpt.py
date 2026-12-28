#!/usr/bin/env python3
"""Serialize GPT metadata from authoritative AIOS geometry."""

import os
import stat
import struct
import uuid
import zlib

from image_writer import geometry
from transfer import write_all

SECTOR = 512
ENTRY_COUNT = 128
ENTRY_SIZE = 128
TABLE_SECTORS = 32


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def crc(data):
    return zlib.crc32(data) & 0xffffffff


def protective_mbr(sectors):
    mbr = bytearray(SECTOR)

    struct.pack_into(
        "<B3sB3sII",
        mbr,
        446,
        0,
        bytes.fromhex("000200"),
        0xee,
        bytes.fromhex("ffffff"),
        1,
        min(sectors - 1, 0xffffffff),
    )

    mbr[510:512] = bytes.fromhex("55aa")

    return bytes(mbr)


def partition_entries(parts):
    table = bytearray(ENTRY_COUNT * ENTRY_SIZE)

    for index, p in enumerate(parts):
        name = p["name"].encode("utf-16-le")

        require(
            len(name) <= 72,
            "Partition name too long",
        )

        struct.pack_into(
            "<16s16sQQQ72s",
            table,
            index * ENTRY_SIZE,
            uuid.UUID(p["type"]).bytes_le,
            uuid.uuid4().bytes_le,
            p["start"],
            p["start"] + p["size"] - 1,
            0,
            name.ljust(72, bytes(1)),
        )

    return bytes(table)


def header(
    current,
    alternate,
    entries_lba,
    last_usable,
    disk_guid,
    table_crc,
):
    value = bytearray(SECTOR)

    struct.pack_into(
        "<8sIIIIQQQQ16sQIII",
        value,
        0,
        b"EFI PART",
        0x00010000,
        92,
        0,
        0,
        current,
        alternate,
        34,
        last_usable,
        disk_guid.bytes_le,
        entries_lba,
        ENTRY_COUNT,
        ENTRY_SIZE,
        table_crc,
    )

    struct.pack_into(
        "<I", value, 16, crc(value[:92])
    )

    return bytes(value)


def serialize(capacity, schema):
    parts = geometry(capacity, schema)

    sectors = capacity // SECTOR
    last_lba = sectors - 1
    last_usable = sectors - 34

    previous_end = 33

    for p in parts:
        end = p["start"] + p["size"] - 1

        require(
            p["start"] > previous_end,
            "Overlapping partitions",
        )

        require(
            end <= last_usable,
            "Partition exceeds usable GPT range",
        )

        previous_end = end

    disk_guid = uuid.uuid4()
    entries = partition_entries(parts)
    table_crc = crc(entries)

    primary = header(
        1,
        last_lba,
        2,
        last_usable,
        disk_guid,
        table_crc,
    )

    backup = header(
        last_lba,
        1,
        last_lba - TABLE_SECTORS,
        last_usable,
        disk_guid,
        table_crc,
    )

    # Backup metadata is written before primary metadata.
    return [
        (
            (last_lba - TABLE_SECTORS) * SECTOR,
            entries,
        ),
        (last_lba * SECTOR, backup),
        (2 * SECTOR, entries),
        (SECTOR, primary),
        (0, protective_mbr(sectors)),
    ]


def write_fixture(fd, capacity, schema):
    """File-backed qualification only.

    Physical devices remain deliberately refused.
    """

    info = os.fstat(fd)

    require(
        stat.S_ISREG(info.st_mode),
        "Physical GPT writes are not enabled",
    )

    require(
        info.st_size == capacity,
        "Fixture capacity mismatch",
    )

    regions = serialize(capacity, schema)

    for offset, data in regions:
        require(
            offset >= 0
            and offset + len(data) <= capacity,
            "GPT metadata outside device boundary",
        )

        write_all(fd, data, offset)

    os.fsync(fd)

    for offset, data in regions:
        require(
            os.pread(fd, len(data), offset) == data,
            "GPT metadata readback mismatch",
        )

    return sum(len(data) for _, data in regions)
