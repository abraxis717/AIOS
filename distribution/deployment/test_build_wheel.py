import tempfile
import unittest

from pathlib import Path

from build_wheel import (
    checksum_for,
    release_metadata,
)


class BuildWheelTests(unittest.TestCase):

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)

        self.root = Path(self.temp.name)
        self.iso = self.root / "aios-0.10.0-x86_64.iso"

        self.iso.write_bytes(b"fixture")

        self.digest = "a" * 64

        self.checksums = self.root / "SHA256SUMS"

        self.checksums.write_text(
            f"{self.digest}  {self.iso.name}\n"
        )

    def test_release_metadata(self):
        result = release_metadata(self.root)

        self.assertEqual(
            result["version"], "0.10.0"
        )

        self.assertEqual(
            result["sha256"], self.digest
        )

    def test_missing_checksum(self):
        self.checksums.write_text("")

        with self.assertRaises(RuntimeError):
            release_metadata(self.root)

    def test_duplicate_checksum(self):
        value = self.checksums.read_text()

        self.checksums.write_text(value * 2)

        with self.assertRaises(RuntimeError):
            release_metadata(self.root)

    def test_invalid_checksum(self):
        self.checksums.write_text(
            f"invalid  {self.iso.name}\n"
        )

        with self.assertRaises(RuntimeError):
            release_metadata(self.root)

    def test_multiple_iso_refusal(self):
        (
            self.root / "aios-0.11.0-x86_64.iso"
        ).write_bytes(b"second")

        with self.assertRaises(RuntimeError):
            release_metadata(self.root)

    def test_wrong_architecture(self):
        self.iso.rename(
            self.root / "aios-0.10.0-aarch64.iso"
        )

        with self.assertRaises(RuntimeError):
            release_metadata(self.root)


if __name__ == "__main__":
    unittest.main()
