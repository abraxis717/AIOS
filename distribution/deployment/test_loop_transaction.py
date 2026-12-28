"""The whole transaction on loop devices made for it, with the real sizes of both layouts.

Needs root, sfdisk, mke2fs, losetup and udevadm, and about 5 GB in the directory that
AIOS_LOOP_FIXTURES names; without that name nothing is run. No other device is touched:
the adapter refuses whatever is not a loop device over the file it has just made.
"""

import contextlib
import io
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

from assemble import assemble
from bundle import LAYOUTS, verify_bundle
from controller import canonical_digest
from linux_transaction import LinuxFixtureAdapter
from transaction import Transaction, TransactionError

HERE = os.environ.get("AIOS_LOOP_FIXTURES")


def loops():
    return subprocess.run(["losetup", "--list", "--noheadings", "--output", "NAME,BACK-FILE"],
                          capture_output=True, text=True, check=True).stdout


@unittest.skipUnless(HERE, "AIOS_LOOP_FIXTURES names no directory for loop fixtures")
class LoopTransactionTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=HERE)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.before = loops()

    def bundle(self, schema):
        """Sparse images of the exact sizes, with something at both ends."""
        layout, files = LAYOUTS[schema], []
        for role, (name, size) in layout.payloads.items():
            path = self.root / f"{role}-{schema}"
            with path.open("wb") as f:
                f.write(role.encode() * 1000)
                f.seek(size - 4096)
                f.write(role.encode()[:1] * 4096)
            files.append(path)
        with contextlib.redirect_stdout(io.StringIO()):
            assemble(*files, self.root / f"bundle-{schema}", "0.10.0", "a" * 40, schema=schema)
        for path in files:
            path.unlink()
        return self.root / f"bundle-{schema}"

    def deploy(self, bundle, capacity, adapter=LinuxFixtureAdapter):
        a = adapter(bundle, self.root / "stick.img", capacity)
        plan = {"manifest_sha256": canonical_digest(verify_bundle(bundle))}
        with contextlib.redirect_stdout(io.StringIO()):
            return Transaction(a, emit=lambda line: None).execute(plan, "QUALIFY-LOOP-ONLY")

    def test_both_layouts(self):
        for schema, layout in LAYOUTS.items():
            with self.subTest(schema=schema):
                bundle, capacity, seen = self.bundle(schema), layout.minimum_target_bytes, []

                class Looked(LinuxFixtureAdapter):
                    def acquire(me):
                        super().acquire()
                        # What must stay: the sectors between the table and the first partition,
                        # and between the last partition and the second table.
                        last = me.parts[2]
                        me.kept = [(40 * 512, 4096), ((last["start"] + last["sectors"]) * 512, 4096)]
                        for offset, size in me.kept:
                            os.pwrite(me.fd, b"\xa5" * size, offset)

                    def verify(me):
                        super().verify()
                        seen.extend(os.pread(me.fd, size, offset) == b"\xa5" * size for offset, size in me.kept)
                        seen.append([p["sectors"] * 512 >> 20 for p in me.parts])

                self.assertEqual(self.deploy(bundle, capacity, Looked)["status"], "PASS")
                self.assertEqual(seen, [True, True, [200, layout.system_bytes >> 20, 682 if schema == 1 else 170]])
                self.assertFalse((self.root / "stick.img").exists())
                self.assertEqual(loops(), self.before)

    def test_failures_leave_nothing(self):
        bundle = self.bundle(2)
        capacity = LAYOUTS[2].minimum_target_bytes
        # Too small: refused before there is any device.
        with self.assertRaises(TransactionError) as e:
            self.deploy(bundle, capacity - 512)
        self.assertEqual((e.exception.receipt["failed_stage"], e.exception.receipt["destructive_started"]), ("PREFLIGHT", False))

        # A payload that changes after it was checked: found, and nothing remains attached.
        class Changed(LinuxFixtureAdapter):
            def acquire(me):
                super().acquire()
                with (bundle / "SYSTEM.img").open("r+b") as f:
                    f.seek(900 << 20)
                    f.write(b"changed")

        with self.assertRaises(TransactionError) as e:
            self.deploy(bundle, capacity, Changed)
        self.assertEqual(e.exception.receipt["failed_stage"], "PUBLISH")
        self.assertIsNone(e.exception.receipt["cleanup_error"])
        self.assertFalse((self.root / "stick.img").exists())
        self.assertEqual(loops(), self.before)


if __name__ == "__main__":
    unittest.main()
