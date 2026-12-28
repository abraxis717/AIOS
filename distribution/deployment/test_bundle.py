import dataclasses
import hashlib
import tempfile
import unittest
import unittest.mock
from pathlib import Path

from bundle import (
    BundleError,
    CURRENT_SCHEMA,
    LAYOUTS,
    MIB,
    MIN_DATA_BYTES,
    deployment_geometry,
    sha256_file,
    validate_manifest,
)


def valid_manifest(schema=CURRENT_SCHEMA):
    layout = LAYOUTS[schema]
    return {
        "schema": schema,
        "architecture": "x86_64",
        "boot_mode": "uefi",
        "version": "0.10.0",
        "source_commit": "a" * 40,
        "profile": "desktop",
        "minimum_target_bytes": layout.minimum_target_bytes,
        "payloads": {
            "efi": {
                "file": "EFI.img",
                "bytes": layout.efi_bytes,
                "sha256": "b" * 64,
            },
            "system": {
                "file": "SYSTEM.img",
                "bytes": layout.system_bytes,
                "sha256": "c" * 64,
            },
        },
    }


class ManifestTests(unittest.TestCase):

    def test_valid(self):
        for schema in LAYOUTS:
            validate_manifest(valid_manifest(schema))

    def test_layouts(self):
        """Exact numbers, so that no edit of the table moves a layout that bundles already have."""
        self.assertEqual(CURRENT_SCHEMA, 2)
        self.assertEqual(
            {n: (l.schema, l.efi_bytes, l.system_bytes, l.minimum_target_bytes) for n, l in LAYOUTS.items()},
            {1: (1, 209_715_200, 1_073_741_824, 2_000_000_000), 2: (2, 209_715_200, 1_610_612_736, 2_000_000_000)},
        )

    def test_size_of_another_layout(self):
        for schema, other in ((1, 2), (2, 1)):
            for change in (
                lambda m: m.update(schema=other),
                lambda m: m["payloads"]["system"].update(bytes=LAYOUTS[other].system_bytes),
            ):
                manifest = valid_manifest(schema)
                change(manifest)
                with self.assertRaisesRegex(BundleError, "geometry: system"):
                    validate_manifest(manifest)

    def test_unknown_schemas(self):
        for schema in (0, 3, -1, 2**64, "2", 2.0, True, None, [2]):
            manifest = valid_manifest()
            manifest["schema"] = schema
            with self.assertRaisesRegex(BundleError, "schema"):
                validate_manifest(manifest)
            with self.assertRaisesRegex(BundleError, "schema"):
                deployment_geometry(8_000_000_000, schema)

    def test_sizes_are_never_taken_from_the_manifest(self):
        for schema in LAYOUTS:
            for value in (0, -1, 1, 2**63, 2**64 + LAYOUTS[schema].system_bytes, float(LAYOUTS[schema].system_bytes), True, None, "1610612736"):
                for role in ("efi", "system"):
                    manifest = valid_manifest(schema)
                    manifest["payloads"][role]["bytes"] = value
                    with self.assertRaises(BundleError):
                        validate_manifest(manifest)
        # The first schema could ask for a larger medium, and still can; the next one can not.
        for schema, good in ((1, True), (2, False)):
            manifest = dict(valid_manifest(schema), minimum_target_bytes=3_000_000_000)
            if good:
                validate_manifest(manifest)
            else:
                with self.assertRaisesRegex(BundleError, "minimum"):
                    validate_manifest(manifest)

    def test_invalid_fields(self):
        cases = {
            "schema": 3,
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
            2**63 - 512,
        ):
            for schema, layout in LAYOUTS.items():
                with self.subTest(capacity=capacity, schema=schema):
                    result = deployment_geometry(capacity, schema)
                    efi, system, data = result["partitions"]

                    self.assertEqual(result["manifest_schema"], schema)
                    self.assertEqual([p["role"] for p in result["partitions"]], ["efi", "system", "data"])
                    self.assertEqual(efi["start"] * 512, MIB)
                    self.assertEqual(efi["sectors"] * 512, layout.efi_bytes)
                    self.assertEqual(system["sectors"] * 512, layout.system_bytes)
                    self.assertEqual(system["start"], efi["start"] + efi["sectors"])
                    self.assertEqual(data["start"], system["start"] + system["sectors"])

                    for p in result["partitions"]:
                        self.assertEqual((p["start"] % 2048, p["sectors"] % 2048), (0, 0))

                    end = data["start"] + data["sectors"]
                    self.assertLessEqual(end, capacity // 512 - 33)
                    self.assertGreater(end + 2048, capacity // 512 - 33)

    def test_what_the_larger_system_costs(self):
        """512 MiB of what is kept from one start to the next, on every medium."""
        size = lambda capacity, schema: deployment_geometry(capacity, schema)["partitions"][2]["sectors"] * 512
        for capacity in (2_000_000_000, 4_000_000_000, 8_000_000_000, 32_000_000_000):
            self.assertEqual(size(capacity, 1) - size(capacity, 2), 512 * MIB)
        self.assertEqual((size(2_000_000_000, 1), size(2_000_000_000, 2)), (682 * MIB, 170 * MIB))

    def test_exact_minimum(self):
        for schema, layout in LAYOUTS.items():
            minimum = layout.minimum_target_bytes
            self.assertGreaterEqual(deployment_geometry(minimum, schema)["partitions"][2]["sectors"] * 512, MIN_DATA_BYTES)
            for capacity in (minimum - 512, 1_000_000_000, 0, -512):
                with self.assertRaisesRegex(BundleError, "smaller than 2 GB"):
                    deployment_geometry(capacity, schema)

    def test_data_space_is_part_of_the_minimum(self):
        # A layout whose minimum were too small for itself is refused, and not laid out.
        with unittest.mock.patch.dict(LAYOUTS, {2: dataclasses.replace(LAYOUTS[2], minimum_target_bytes=1)}):
            fits = (1 + 200 + 1536 + 64) * MIB + 33 * 512
            self.assertEqual(deployment_geometry(fits, 2)["partitions"][2]["sectors"] * 512, 64 * MIB)
            for capacity in (fits - 512, 1737 * MIB, 512):
                with self.assertRaisesRegex(BundleError, "data space"):
                    deployment_geometry(capacity, 2)

    def test_unqualified_sector_size(self):
        for size in (4096, 1024, 0, 512.0, True):
            with self.assertRaisesRegex(BundleError, "sector size"):
                deployment_geometry(8_000_000_000, 2, size)

    def test_senseless_capacity(self):
        for capacity in (2_000_000_001, 2**63, 2**64, 8e9, "8000000000", None, True):
            with self.assertRaises(BundleError):
                deployment_geometry(capacity, 2)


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
