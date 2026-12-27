import os
import tempfile
import unittest

from persistence import (
    filesystem_blocks,
    formatter_command,
    inspect_superblock,
    provision_fixture,
)

MIB = 1024**2


class PersistenceTests(unittest.TestCase):

    def test_exact_blocks(self):
        self.assertEqual(
            filesystem_blocks(
                MIB, 128 * MIB, 256 * MIB
            ),
            32768,
        )

    def test_small_refusal(self):
        with self.assertRaises(RuntimeError):
            filesystem_blocks(
                MIB, MIB, 256 * MIB
            )

    def test_unaligned_offset(self):
        with self.assertRaises(RuntimeError):
            filesystem_blocks(
                512, 128 * MIB, 256 * MIB
            )

    def test_unaligned_size(self):
        with self.assertRaises(RuntimeError):
            filesystem_blocks(
                MIB,
                128 * MIB + 512,
                256 * MIB,
            )

    def test_outside_capacity(self):
        with self.assertRaises(RuntimeError):
            filesystem_blocks(
                MIB, 256 * MIB, 256 * MIB
            )

    def test_explicit_descriptor_and_blocks(self):
        command = formatter_command(
            123, MIB, 128 * MIB, 256 * MIB
        )

        self.assertEqual(
            command[-2], "/proc/self/fd/123"
        )

        self.assertEqual(command[-1], "32768")

        self.assertTrue(
            any(
                "offset=1048576" in arg
                and "nodiscard" in arg
                for arg in command
            )
        )

    def test_character_device_refusal(self):
        fd = os.open("/dev/null", os.O_RDONLY)

        try:
            with self.assertRaises(RuntimeError):
                provision_fixture(
                    fd, MIB,
                    128 * MIB, 256 * MIB,
                )
        finally:
            os.close(fd)

    def test_invalid_superblock(self):
        with tempfile.TemporaryFile() as f:
            f.truncate(8192)

            with self.assertRaises(RuntimeError):
                inspect_superblock(f.fileno(), 0)


if __name__ == "__main__":
    unittest.main()
