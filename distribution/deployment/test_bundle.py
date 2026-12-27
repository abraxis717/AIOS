import copy
import hashlib
import tempfile
import unittest
from pathlib import Path

from bundle import (
    BundleError,
    EFI_BYTES,
    SYSTEM_BYTES,
    MIN_TARGET_BYTES,
    deployment_geometry,
    sha256_file,
    validate_manifest,
)


def valid_manifest():
    return {
        "schema": 1,
        "architecture": "x86_64",
        "boot_mode": "uefi",
        "version": "0.10.0",
        "source_commit": "a" * 40,
        "profile": "desktop",
        "minimum_target_bytes": MIN_TARGET_BYTES,
        "payloads": {
            "efi": {
                "file": "EFI.img",
                "bytes": EFI_BYTES,
                "sha256": "b" * 64,
            },
            "system": {
                "file": "SYSTEM.img",
                "bytes": SYSTEM_BYTES,
                "sha256": "c" * 64,
            },
        },
    }


class ManifestTests(unittest.TestCase):

    def test_valid(self):
        validate_manifest(valid_manifest())

    def test_invalid_fields(self):
        cases = {
            "schema": 2,
            "architecture": "aarch64",
            "boot_mode": "bios",
            "version": "../release",
            "source_commit": "unknown",
            "profile": "unknown",
            "minimum_target_bytes": 1,
        }

        for key, value in cases.items():
            with self.subTest(key=key):
                manifest = valid_manifest()
                manifest[key] = value

                with self.assertRaises(BundleError):
                    validate_manifest(manifest)

    def test_path_escape(self):
        manifest = valid_manifest()
        manifest["payloads"]["efi"]["file"] = "../EFI.img"

        with self.assertRaises(BundleError):
            validate_manifest(manifest)

    def test_wrong_size(self):
        manifest = valid_manifest()
        manifest["payloads"]["system"]["bytes"] = 1

        with self.assertRaises(BundleError):
            validate_manifest(manifest)

    def test_invalid_hash(self):
        manifest = valid_manifest()
        manifest["payloads"]["efi"]["sha256"] = "invalid"

        with self.assertRaises(BundleError):
            validate_manifest(manifest)

    def test_extra_payload(self):
        manifest = valid_manifest()
        manifest["payloads"]["unexpected"] = {}

        with self.assertRaises(BundleError):
            validate_manifest(manifest)


class GeometryTests(unittest.TestCase):

    def test_capacity_range(self):
        for capacity in (
            2_000_000_000,
            5_000_000_000,
            250_148_290_560,
            1_000_000_000_000,
        ):
            with self.subTest(capacity=capacity):
                result = deployment_geometry(capacity)
                partitions = result["partitions"]

                self.assertEqual(len(partitions), 3)

                self.assertEqual(
                    partitions[0]["sectors"] * 512,
                    EFI_BYTES,
                )

                self.assertEqual(
                    partitions[1]["sectors"] * 512,
                    SYSTEM_BYTES,
                )

                for first, second in zip(
                    partitions, partitions[1:]
                ):
                    self.assertLessEqual(
                        first["start"] + first["sectors"],
                        second["start"],
                    )

                self.assertLessEqual(
                    partitions[-1]["start"]
                    + partitions[-1]["sectors"],
                    capacity // 512 - 33,
                )

    def test_small_target(self):
        with self.assertRaises(BundleError):
            deployment_geometry(1_000_000_000)

    def test_unqualified_sector_size(self):
        with self.assertRaises(BundleError):
            deployment_geometry(8_000_000_000, 4096)

    def test_unaligned_capacity(self):
        with self.assertRaises(BundleError):
            deployment_geometry(2_000_000_001)


class IntegrityTests(unittest.TestCase):

    def test_hash_and_progress(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "payload"
            payload = b"AIOS portable release"
            path.write_bytes(payload)

            events = []

            result = sha256_file(
                path,
                lambda *args: events.append(args),
            )

            self.assertEqual(
                result,
                hashlib.sha256(payload).hexdigest(),
            )

            self.assertEqual(
                events[-1],
                ("payload", len(payload), len(payload)),
            )

    def test_symlink_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "payload"
            path.write_bytes(b"AIOS")

            link = Path(tmp) / "link"
            link.symlink_to(path)

            with self.assertRaises(BundleError):
                sha256_file(link)

    def test_directory_refusal(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(BundleError):
                sha256_file(Path(tmp))


if __name__ == "__main__":
    unittest.main(verbosity=2)
