import os
import struct
import tempfile
import unittest

from gpt import (
    crc,
    serialize,
    write_fixture,
)

from image_writer import geometry


class GPTTests(unittest.TestCase):

    def test_metadata_size(self):
        for capacity in (
            2_000_000_000,
            5_000_000_000,
            250_148_290_560,
            1_000_000_000_000,
        ):
            regions = serialize(capacity, 2)

            self.assertEqual(
                sum(len(data) for _, data in regions),
                34304,
            )

    def test_protective_mbr(self):
        regions = dict(serialize(2_000_000_000, 2))

        mbr = regions[0]

        self.assertEqual(mbr[450], 0xee)

        self.assertEqual(
            mbr[510:512],
            bytes.fromhex("55aa"),
        )

    def test_header_crc(self):
        capacity = 2_000_000_000

        regions = dict(serialize(capacity, 2))

        for offset in (512, capacity - 512):
            value = bytearray(regions[offset])

            self.assertEqual(
                value[:8], b"EFI PART"
            )

            expected = struct.unpack_from(
                "<I", value, 16
            )[0]

            struct.pack_into("<I", value, 16, 0)

            self.assertEqual(
                crc(value[:92]), expected
            )

    def test_table_crc(self):
        capacity = 2_000_000_000
        regions = dict(serialize(capacity, 2))

        expected = struct.unpack_from(
            "<I", regions[512], 88
        )[0]

        self.assertEqual(
            crc(regions[1024]), expected
        )

        self.assertEqual(
            regions[1024],
            regions[capacity - 33 * 512],
        )

    def test_geometry(self):
        capacity = 2_000_000_000

        table = dict(serialize(capacity, 2))[1024]

        for index, p in enumerate(
            geometry(capacity, 2)
        ):
            first, last = struct.unpack_from(
                "<QQ",
                table,
                index * 128 + 32,
            )

            self.assertEqual(first, p["start"])

            self.assertEqual(
                last - first + 1,
                p["size"],
            )

    def test_character_device_refusal(self):
        fd = os.open("/dev/null", os.O_RDONLY)

        try:
            with self.assertRaises(RuntimeError):
                write_fixture(fd, 2_000_000_000, 2)
        finally:
            os.close(fd)

    def test_wrong_capacity_refusal(self):
        with tempfile.TemporaryFile() as f:
            with self.assertRaises(RuntimeError):
                write_fixture(
                    f.fileno(), 2_000_000_000, 2
                )


if __name__ == "__main__":
    unittest.main()
