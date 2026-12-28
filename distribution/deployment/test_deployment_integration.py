import struct
import tempfile
import unittest
from pathlib import Path

from bundle import LAYOUTS, deployment_geometry
from image_writer import geometry
from compile_iso import (
    resolve_fat_path,
    validate_efi_x64,
)


class GeometryAuthorityTests(unittest.TestCase):

    def test_planner_writer_parity(self):
        for capacity in (
            2_000_000_000,
            5_000_000_000,
            8_000_000_000,
            32_000_000_000,
            64_000_000_000,
            250_148_290_560,
            1_000_000_000_000,
        ):
          for schema in LAYOUTS:
            with self.subTest(capacity=capacity, schema=schema):
                planned = deployment_geometry(
                    capacity, schema, 512
                )["partitions"]

                written = geometry(capacity, schema)

                self.assertEqual(
                    len(planned), len(written)
                )

                for p, w in zip(planned, written):
                    self.assertEqual(
                        p["start"], w["start"]
                    )

                    self.assertEqual(
                        p["sectors"], w["size"]
                    )


class FATPathTests(unittest.TestCase):

    def test_mixed_case(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)

            path = root / "EFI" / "BOOT"
            path.mkdir(parents=True)

            executable = path / "BOOTx64.EFI"
            executable.write_bytes(b"fixture")

            self.assertEqual(
                resolve_fat_path(
                    root, "efi/boot/bootx64.efi"
                ),
                executable,
            )

    def test_missing_path(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(RuntimeError):
                resolve_fat_path(
                    Path(d), "missing.efi"
                )

    def test_ambiguous_path(self):
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)

            (root / "BOOT").mkdir()
            (root / "boot").mkdir()

            with self.assertRaises(RuntimeError):
                resolve_fat_path(root, "Boot")

    def test_parent_traversal(self):
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(RuntimeError):
                resolve_fat_path(
                    Path(d), "../outside"
                )


class EFIValidationTests(unittest.TestCase):

    def executable(
        self,
        path,
        machine=0x8664,
        signature=bytes.fromhex("50450000"),
    ):
        data = bytearray(256)

        data[:2] = b"MZ"

        struct.pack_into(
            "<I", data, 60, 128
        )

        data[128:132] = signature

        struct.pack_into(
            "<H", data, 132, machine
        )

        path.write_bytes(data)

    def test_valid_x64_header(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "BOOTx64.EFI"

            self.executable(p)

            validate_efi_x64(p)

    def test_wrong_architecture(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "BOOTx64.EFI"

            self.executable(
                p, machine=0x014c
            )

            with self.assertRaises(RuntimeError):
                validate_efi_x64(p)

    def test_invalid_signature(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "BOOTx64.EFI"

            self.executable(
                p, signature=b"FAIL"
            )

            with self.assertRaises(RuntimeError):
                validate_efi_x64(p)

    def test_truncated_header(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "BOOTx64.EFI"
            p.write_bytes(b"MZ")

            with self.assertRaises(RuntimeError):
                validate_efi_x64(p)


if __name__ == "__main__":
    unittest.main()
