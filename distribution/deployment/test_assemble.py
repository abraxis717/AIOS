import contextlib
import hashlib
import io
import json
import tempfile
import unittest
from pathlib import Path

from unittest import mock

from assemble import assemble, copy_payload
from bundle import BundleError, LAYOUTS, Layout, verify_bundle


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


class LayoutTests(unittest.TestCase):
    """The real sizes are only in the table; the files here are small ones."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        small = {1: Layout(1, 4096, 8192, 2_000_000_000), 2: Layout(2, 4096, 12288, 2_000_000_000)}
        patch = mock.patch.dict(LAYOUTS, small)
        patch.start()
        self.addCleanup(patch.stop)
        (self.root / "efi").write_bytes(b"E" * 4096)
        for schema in small:
            (self.root / f"system-{schema}").write_bytes(bytes([schema]) * small[schema].system_bytes)

    def make(self, name, images, **more):
        with contextlib.redirect_stdout(io.StringIO()):
            assemble(self.root / "efi", self.root / f"system-{images}", self.root / name, "0.10.0", "a" * 40, **more)
        return self.root / name

    def test_new_and_legacy(self):
        self.assertEqual(verify_bundle(self.make("new", 2))["schema"], 2)
        self.assertEqual(verify_bundle(self.make("old", 1, schema=1))["schema"], 1)
        # From before anyone read it.
        (self.root / "old/SHA256SUMS").unlink()
        verify_bundle(self.root / "old")
        (self.root / "new/SHA256SUMS").unlink()
        with self.assertRaises(FileNotFoundError):
            verify_bundle(self.root / "new")

    def test_images_of_the_other_layout(self):
        before = sorted(self.root.iterdir())
        for images, schema in ((1, 2), (2, 1)):
            with self.assertRaisesRegex(BundleError, f"layout {schema} has"):
                self.make("wrong", images, schema=schema)
        with self.assertRaisesRegex(BundleError, "schema"):
            self.make("wrong", 2, schema=3)
        self.assertEqual(sorted(self.root.iterdir()), before)

    def test_relabelled_bundle(self):
        for name, images, other in (("new", 2, 1), ("old", 1, 2)):
            bundle = self.make(name, images, schema=images)
            manifest = json.loads((bundle / "manifest.json").read_text())
            for change in (dict(schema=other), dict(payloads=dict(manifest["payloads"], system=dict(manifest["payloads"]["system"], bytes=LAYOUTS[other].system_bytes)))):
                (bundle / "manifest.json").write_text(json.dumps(dict(manifest, **change)))
                with self.assertRaisesRegex(BundleError, "geometry: system"):
                    verify_bundle(bundle)

    def test_checksums(self):
        for schema in (1, 2):
            bundle = self.make(f"sums-{schema}", schema, schema=schema)
            sums = (bundle / "SHA256SUMS").read_text()
            for bad in (sums.replace(sums[:8], "00000000", 1), "", sums + sums, sums + "0" * 64 + "  more\n", sums.replace("SYSTEM.img", "../SYSTEM.img"), "x\n" * 3):
                (bundle / "SHA256SUMS").write_text(bad)
                with self.assertRaisesRegex(BundleError, "Checksum list"):
                    verify_bundle(bundle)
            (bundle / "SHA256SUMS").write_text(sums)
            image = bytearray((bundle / "SYSTEM.img").read_bytes())
            image[5000] ^= 1
            (bundle / "SYSTEM.img").write_bytes(image)
            with self.assertRaisesRegex(BundleError, "checksum mismatch: system"):
                verify_bundle(bundle)
            (bundle / "SYSTEM.img").write_bytes(image[:-1])
            with self.assertRaisesRegex(BundleError, "size mismatch: system"):
                verify_bundle(bundle)

    def test_nothing_is_left_of_a_failure(self):
        before = sorted(p.name for p in self.root.iterdir())
        for at in ("assemble.verify_bundle", "assemble.copy_payload"):
            with mock.patch(at, side_effect=OSError("no space")), self.assertRaises(OSError):
                self.make("half", 2)
            self.assertEqual(sorted(p.name for p in self.root.iterdir()), before)


if __name__ == "__main__":
    unittest.main(verbosity=2)
