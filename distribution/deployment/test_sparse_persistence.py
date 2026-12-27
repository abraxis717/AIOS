import os
import tempfile
import unittest

from sparse_persistence import (
    inventory,
    copy_fixture,
)


class SparseTests(unittest.TestCase):

    def setUp(self):
        self.src = tempfile.TemporaryFile()
        self.dst = tempfile.TemporaryFile()

        self.addCleanup(self.src.close)
        self.addCleanup(self.dst.close)

        self.src.truncate(1024**2)
        self.dst.truncate(2 * 1024**2)

        os.pwrite(
            self.src.fileno(),
            b"A" * 4096,
            65536,
        )

        os.fsync(self.src.fileno())

    def test_inventory(self):
        extents = inventory(self.src.fileno())

        self.assertTrue(extents)

        for start, size in extents:
            self.assertGreater(size, 0)
            self.assertLessEqual(
                start + size, 1024**2
            )

    def test_sparse_copy(self):
        written = copy_fixture(
            self.src.fileno(),
            self.dst.fileno(),
            4096,
            2 * 1024**2,
        )

        self.assertGreater(written, 0)

        self.assertEqual(
            os.pread(
                self.dst.fileno(),
                4096,
                65536 + 4096,
            ),
            b"A" * 4096,
        )

    def test_dirty_destination_refusal(self):
        os.pwrite(
            self.dst.fileno(), b"X", 8192
        )

        with self.assertRaises(RuntimeError):
            copy_fixture(
                self.src.fileno(),
                self.dst.fileno(),
                4096,
                2 * 1024**2,
            )

    def test_boundary_refusal(self):
        with self.assertRaises(RuntimeError):
            copy_fixture(
                self.src.fileno(),
                self.dst.fileno(),
                2 * 1024**2,
                2 * 1024**2,
            )

    def test_alias_refusal(self):
        with self.assertRaises(RuntimeError):
            copy_fixture(
                self.src.fileno(),
                self.src.fileno(),
                0,
                1024**2,
            )

    def test_character_device_refusal(self):
        fd = os.open("/dev/null", os.O_RDWR)

        try:
            with self.assertRaises(RuntimeError):
                copy_fixture(
                    self.src.fileno(),
                    fd,
                    0,
                    1024**2,
                )
        finally:
            os.close(fd)


if __name__ == "__main__":
    unittest.main()
