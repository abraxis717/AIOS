from bundle import BundleError
import hashlib
import tempfile
import unittest
from pathlib import Path

from image_writer import (
    geometry,
    gpt_script,
    copy_region,
    verify_region,
    regular,
)


class GeometryTests(unittest.TestCase):
    def test_capacities(self):
        for capacity in (
            2_000_000_000,
            5_000_000_000,
            250_148_290_560,
        ):
          for schema, system in ((1, 2097152), (2, 3145728)):
            parts = geometry(capacity, schema)

            self.assertEqual(len(parts), 3)
            self.assertEqual(parts[0]["start"], 2048)
            self.assertEqual(parts[0]["size"], 409600)
            self.assertEqual(parts[1]["size"], system)

            for left, right in zip(parts, parts[1:]):
                self.assertLessEqual(
                    left["start"] + left["size"],
                    right["start"],
                )

            self.assertLessEqual(
                parts[-1]["start"] + parts[-1]["size"],
                capacity // 512 - 33,
            )

    def test_small(self):
        with self.assertRaises(BundleError):
            geometry(1024, 2)

    def test_unaligned(self):
        with self.assertRaises(BundleError):
            geometry(2_000_000_001, 2)

    def test_gpt(self):
        script = gpt_script(geometry(2_000_000_000, 2))

        self.assertIn("label: gpt", script)
        self.assertIn('name="AIOS_DATA"', script)


class WriterTests(unittest.TestCase):
    def test_copy_and_verify(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            source = root / "source"
            image = root / "image"

            source.write_bytes(b"A" * 512)
            image.write_bytes(b"\0" * 4096)

            partition = {
                "name": "fixture",
                "start": 2,
                "size": 1,
            }

            digest = copy_region(
                source, image, partition
            )

            self.assertEqual(
                digest,
                hashlib.sha256(b"A" * 512).hexdigest(),
            )

            verify_region(image, partition, digest)

            self.assertEqual(
                image.read_bytes()[1024:1536],
                b"A" * 512,
            )

    def test_device_refusal(self):
        with self.assertRaises(RuntimeError):
            regular(Path("/dev/null"))

    def test_symlink_refusal(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            source = root / "source"
            link = root / "link"

            source.write_bytes(b"fixture")
            link.symlink_to(source)

            with self.assertRaises(RuntimeError):
                regular(link)

    def test_readback_corruption(self):
        with tempfile.TemporaryDirectory() as d:
            image = Path(d) / "image"

            image.write_bytes(b"B" * 512)

            with self.assertRaises(RuntimeError):
                verify_region(
                    image,
                    {
                        "name": "fixture",
                        "start": 0,
                        "size": 1,
                    },
                    hashlib.sha256(b"A" * 512).hexdigest(),
                )


if __name__ == "__main__":
    unittest.main()
