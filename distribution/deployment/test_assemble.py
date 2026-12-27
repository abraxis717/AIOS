import hashlib
import tempfile
import unittest
from pathlib import Path

from assemble import assemble, copy_payload
from bundle import BundleError


class AssemblyTests(unittest.TestCase):

    def test_copy_integrity(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            destination = root / "destination"

            data = b"AIOS release payload" * 1024

            source.write_bytes(data)

            digest = copy_payload(
                source,
                destination,
                len(data),
            )

            self.assertEqual(
                digest,
                hashlib.sha256(data).hexdigest(),
            )

            self.assertEqual(
                destination.read_bytes(),
                data,
            )

    def test_size_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            destination = root / "destination"

            source.write_bytes(b"AIOS")

            with self.assertRaises(BundleError):
                copy_payload(
                    source,
                    destination,
                    1024,
                )

            self.assertFalse(destination.exists())

    def test_existing_destination(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            source = root / "source"
            destination = root / "destination"

            source.write_bytes(b"AIOS")
            destination.write_bytes(b"preserve")

            with self.assertRaises(FileExistsError):
                copy_payload(
                    source,
                    destination,
                    4,
                )

            self.assertEqual(
                destination.read_bytes(),
                b"preserve",
            )

    def test_existing_bundle_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            with self.assertRaises(BundleError):
                assemble(
                    root / "efi",
                    root / "system",
                    root,
                    "0.10.0",
                    "a" * 40,
                )

    def test_invalid_image_geometry(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            efi = root / "efi"
            system = root / "system"
            output = root / "release"

            efi.write_bytes(b"EFI")
            system.write_bytes(b"SYSTEM")

            with self.assertRaises(BundleError):
                assemble(
                    efi,
                    system,
                    output,
                    "0.10.0",
                    "a" * 40,
                )

            self.assertFalse(output.exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
