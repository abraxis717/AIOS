import hashlib
import os
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from transfer import (
    TransferError,
    open_payload,
    open_block_exclusive,
    validate_region,
    transfer,
    write_all,
)


class RegionTests(unittest.TestCase):

    def test_valid(self):
        validate_region(512, 512, 4096)

    def test_negative_offset(self):
        with self.assertRaises(TransferError):
            validate_region(-512, 512, 4096)

    def test_unaligned(self):
        with self.assertRaises(TransferError):
            validate_region(1, 512, 4096)

    def test_overflow(self):
        with self.assertRaises(TransferError):
            validate_region(4096, 512, 4096)

    def test_zero_size(self):
        with self.assertRaises(TransferError):
            validate_region(0, 0, 4096)


class TransferTests(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

        root = Path(self.tmp.name)

        self.source = root / "payload"
        self.target = root / "target"

        self.payload = b"A" * 1024

        self.source.write_bytes(self.payload)
        self.target.write_bytes(b"Z" * 4096)

        self.expected = hashlib.sha256(
            self.payload
        ).hexdigest()

    def perform(self, expected=None, capacity=4096):
        src = open_payload(self.source, 1024)

        try:
            dst = os.open(self.target, os.O_RDWR)

            try:
                return transfer(
                    src,
                    dst,
                    512,
                    1024,
                    capacity,
                    expected or self.expected,
                    "fixture",
                )

            finally:
                os.close(dst)

        finally:
            os.close(src)

    def test_transfer(self):
        self.assertEqual(
            self.perform(), self.expected
        )

        observed = self.target.read_bytes()

        self.assertEqual(
            observed[:512], b"Z" * 512
        )

        self.assertEqual(
            observed[512:1536], self.payload
        )

        self.assertEqual(
            observed[1536:], b"Z" * 2560
        )

    def test_wrong_digest_no_write(self):
        before = self.target.read_bytes()

        with self.assertRaises(TransferError):
            self.perform("0" * 64)

        self.assertEqual(
            self.target.read_bytes(), before
        )

    def test_wrong_capacity_no_write(self):
        before = self.target.read_bytes()

        with self.assertRaises(TransferError):
            self.perform(capacity=8192)

        self.assertEqual(
            self.target.read_bytes(), before
        )

    def test_payload_size_mismatch(self):
        with self.assertRaises(TransferError):
            open_payload(self.source, 512)

    def test_payload_symlink_refusal(self):
        link = self.source.parent / "link"
        link.symlink_to(self.source)

        with self.assertRaises(OSError):
            open_payload(link, 1024)

    def test_regular_file_block_refusal(self):
        with self.assertRaises(TransferError):
            open_block_exclusive(self.target, 0)

    def test_alias_refusal(self):
        fd = os.open(self.source, os.O_RDWR)

        try:
            with self.assertRaises(TransferError):
                transfer(
                    fd, fd, 0, 1024, 1024,
                    self.expected,
                )
        finally:
            os.close(fd)

    def test_short_write_recovery(self):
        with patch(
            "transfer.os.pwrite",
            side_effect=[2, 2],
        ) as writer:

            write_all(123, b"ABCD", 512)

            self.assertEqual(writer.call_count, 2)

            self.assertEqual(
                writer.call_args_list[1].args[2],
                514,
            )

    def test_zero_write_refusal(self):
        with patch(
            "transfer.os.pwrite", return_value=0
        ):
            with self.assertRaises(TransferError):
                write_all(123, b"ABCD", 512)


if __name__ == "__main__":
    unittest.main()
