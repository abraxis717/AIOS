"""aios-topology on made-up machines and on this one. Usage: topology_receipt_check.py PROGRAM"""

import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

program = sys.argv.pop(1)
FIXTURE = Path(__file__).parent / "fixtures/inventory/i915-sparse.txt"
REASONS = r"NOT_COMPARED \(.+\)"


def ask(*arguments):
    r = subprocess.run([program, *map(str, arguments)], capture_output=True, text=True, timeout=60)
    return r, dict(line.split("=", 1) for line in r.stdout.splitlines())


class Machine:
    """A notebook with an Intel GPU, as the kernel would show it: twice, by sysfs and by /proc."""

    def __init__(self, root, access="granted"):
        self.root = root
        self.bus = []
        self.put("proc/sys/kernel/arch", "x86_64\n")
        self.put("proc/sys/kernel/osrelease", "6.9.1-of-somebody\n")
        self.put("proc/self/status", "Cpus_allowed_list:\t0-1\n")
        cpus = ""
        for c in range(2):
            cpus += f"processor\t: {c}\nmodel name\t: Made up\nphysical id\t: 0\ncore id\t\t: {c}\nflags\t\t: fpu\n\n"
            top = f"sys/devices/system/cpu/cpu{c}/topology/"
            for name, text in (("physical_package_id", "0"), ("core_id", str(c)), ("die_id", "0"), ("thread_siblings_list", str(c)), ("core_cpus_list", str(c))):
                self.put(top + name, text + "\n")
        self.put("proc/cpuinfo", cpus)
        for name in ("online", "present", "possible"):
            self.put(f"sys/devices/system/cpu/{name}", "0-1\n")
        self.device("0000:00:02.0", 0x8086, 0x8A5A, 0x030000, "i915")
        self.device("0000:00:14.3", 0x8086, 0x34F0, 0x028000, None)
        gpu = "sys/devices/pci0000:00/0000:00:02.0"
        for name in ("card0", "renderD128"):
            (root / gpu / "drm" / name).mkdir(parents=True)
            (root / gpu / "drm" / name / "device").symlink_to("../..")
            self.link(f"sys/class/drm/{name}", f"../../devices/pci0000:00/0000:00:02.0/drm/{name}")
            self.put(f"query/{name}/access", access)
            self.put(f"dev/dri/{name}", "")
        for connector, status, enabled, modes in (("eDP-1", "connected", "enabled", "1920x1080\n"), ("DP-1", "disconnected", "disabled", "")):
            at = f"{gpu}/drm/card0/card0-{connector}"
            self.put(at + "/status", status + "\n")
            self.put(at + "/enabled", enabled + "\n")
            self.put(at + "/modes", modes)
            self.link(f"sys/class/drm/card0-{connector}", f"../../devices/pci0000:00/0000:00:02.0/drm/card0/card0-{connector}")
        lines = [line for line in FIXTURE.read_text().splitlines() if not line.startswith("#")]
        self.put("query/renderD128/i915.topology", bytes.fromhex("".join(lines)))
        classes = [0, 1, 2, 2, 3]
        self.put("query/renderD128/i915.engines", struct.pack("<I12x", len(classes)) + b"".join(
            struct.pack("<HH12xQ32x", c, classes[:i].count(c), 0) for i, c in enumerate(classes)))
        self.write_bus()
        # 25 of 0/0, 0/2, 0/3, 2/1 and 2/4: 10 + 5 + 1 + 4 + 9.
        self.put("sys/kernel/debug/dri/0/i915_sseu_status", "SSEU Device Info\n  Available Slice Mask: 0005\n  Available EU Total: 29\nSSEU Device Status\n")

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data if isinstance(data, bytes) else data.encode())

    def link(self, name, to):
        (self.root / name).parent.mkdir(parents=True, exist_ok=True)
        (self.root / name).symlink_to(to)

    def device(self, place, vendor, device, kind, driver):
        at = f"sys/devices/pci0000:00/{place}"
        for name, text in (("vendor", f"{vendor:#06x}"), ("device", f"{device:#06x}"), ("class", f"{kind:#08x}"), ("numa_node", "-1")):
            self.put(f"{at}/{name}", text + "\n")
        self.link(f"sys/bus/pci/devices/{place}", f"../../../devices/pci0000:00/{place}")
        if driver:
            self.link(f"{at}/driver", f"/nowhere/{driver}")
        bus, slot, function = int(place[5:7], 16), int(place[8:10], 16), int(place[11])
        self.bus.append([bus << 8 | slot << 3 | function, vendor << 16 | device, driver])

    def write_bus(self):
        self.put("proc/bus/pci/devices", "".join(f"{p:04x}\t{i:08x}\t10" + "\t0" * 14 + (f"\t{d}" if d else "") + "\n" for p, i, d in self.bus))


class ReceiptTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / "machine"

    def test_agreeing(self):
        m = Machine(self.root)
        before = sorted(self.root.rglob("*"))
        r, said = ask("--root", self.root)
        self.assertEqual((r.returncode, r.stderr), (0, ""), r.stdout)
        self.assertEqual(sorted(self.root.rglob("*")), before)
        for key, words in {
            "EVIDENCE": "recorded", "PHYSICAL_HARDWARE": "no", "SYSTEM": "linux 6.9.1",
            "GPU0": "8086:8a5a, driver i915, .*behind 0 bridges.*", "GPU0_UNIT_COUNTS": "slices 2, subslices 5, .*units 29, threads of a unit unknown.*",
            "GPU0_SLICE_MASK": "0,2 of 3", "GPU0_SUBSLICE_MASKS": r"1x \{0,2-3 of 5\}, 1x \{1,4 of 5\}",
            "GPU0_UNIT_MASKS": r"1x \{0-9 of 10\}, 1x \{0,2,4,6,8 of 10\}, 1x \{9 of 10\}, 1x \{4-7 of 10\}, 1x \{1-9 of 10\}",
            "GPU0_ENGINES": "1 .*, 1 .*, 2 .*, 1 .*", "GPU0_CONNECTORS": "2, with a display 1, showing a picture 1",
            "DISPLAY_CONTINUITY": "GPU0 working", "COMPUTE_ELIGIBLE": "GPU0 .*",
            "COMPARE_PROCESSORS": r"AGREES \(2\)", "COMPARE_CORES": r"AGREES \(2\)", "COMPARE_ALLOWED": REASONS, "COMPARE_CACHES_OF_ONE_PROCESSOR": REASONS,
            "COMPARE_PCI_FUNCTIONS": r"AGREES \(2\)", "COMPARE_PCI_IDENTITIES": r"AGREES \(2\)", "COMPARE_PCI_DRIVERS": r"AGREES \(2\)",
            "COMPARE_GRAPHICS_ENTRIES": r"AGREES \(2\)", "COMPARE_EXECUTION_UNITS": r"AGREES \(29\)",
            "SCANS": "2, the same, .*", "TRUNCATED": "no", "RESULT": "CONSISTENT.*", "QUALIFICATION": "none, .*PRODUCTION_QUALIFIED=false",
        }.items():
            self.assertRegex(said.get(key, ""), rf"^{words}$", key)
        self.assertIn("eu 29 name only", said["ADDRESSABLE"])
        self.assertIn("engine 5 engine", said["ADDRESSABLE"])
        # Where a device is and what somebody called the kernel is nobody's business.
        self.assertNotRegex(r.stdout, r"[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\.[0-7]|somebody|" + re.escape(str(self.root)))
        self.assertLess(len(r.stdout), 8192)

    def test_disagreeing(self):
        def lost(m):
            del m.bus[1]
        def other(m):
            m.bus[1][1] ^= 1
        def bound(m):
            m.bus[1][2] = "iwlwifi"
        for i, (change, key, words) in enumerate((
            (lost, "PCI_FUNCTIONS", "graph 2, system 1"), (other, "PCI_IDENTITIES", "graph 1, system 2"), (bound, "PCI_DRIVERS", "graph 1, system 2"),
        )):
            m = Machine(self.root / str(i))
            change(m)
            m.write_bus()
            r, said = ask("--root", m.root)
            self.assertEqual(said[f"COMPARE_{key}"], f"DIFFERS ({words})")
            self.assertTrue(said["RESULT"].startswith("INCONSISTENT"), r.stdout)
            self.assertEqual(r.returncode, 1)
        m = Machine(self.root / "units")
        m.put("sys/kernel/debug/dri/0/i915_sseu_status", "  Available EU Total: 32\n")
        self.assertEqual(ask("--root", m.root)[1]["COMPARE_EXECUTION_UNITS"], "DIFFERS (graph 29, system 32)")
        m = Machine(self.root / "entry")
        (m.root / "dev/dri/renderD129").touch()
        self.assertEqual(ask("--root", m.root)[1]["COMPARE_GRAPHICS_ENTRIES"], "DIFFERS (graph 2, system 3)")

    def test_what_can_not_be_seen(self):
        m = Machine(self.root, access="denied")
        (m.root / "query/renderD128/i915.topology").unlink()        # who may not open it gets no answer
        r, said = ask("--root", m.root)
        self.assertRegex(said["GPU0_UNIT_COUNTS"], r"units unknown\(unsupported\)")
        self.assertIn("denied", said["GPU0_ENTRIES"])
        self.assertIn("eu.count (unsupported)", said["GPU0_HIDDEN"])
        self.assertEqual((said["GPU0_SUBSLICE_MASKS"], said["GPU0_UNIT_MASKS"]), ("not exposed", "not exposed"))
        self.assertRegex(said["COMPARE_EXECUTION_UNITS"], REASONS)
        # Nothing to compare with is no agreement.
        empty = self.root / "empty"
        empty.mkdir()
        r, said = ask("--root", empty)
        self.assertEqual(r.returncode, 1)
        self.assertRegex(said["RESULT"], "^INCOMPLETE")

    def test_no_sysfs(self):
        """As where packages are built: /proc has everything, /sys nothing. That is not seen, and not gone."""
        m = Machine(self.root)
        shutil.rmtree(m.root / "sys")
        r, said = ask("--root", m.root)
        self.assertEqual(r.returncode, 1)
        self.assertRegex(said["RESULT"], "^INCOMPLETE")
        for key in ("PCI_FUNCTIONS", "PCI_IDENTITIES", "PCI_DRIVERS", "PROCESSORS", "GRAPHICS_ENTRIES"):
            self.assertRegex(said[f"COMPARE_{key}"], REASONS)

    def test_usage(self):
        for arguments in (["--root"], ["x"], ["--root", "x", "y"], ["--output", "x"]):
            self.assertEqual(ask(*arguments)[0].returncode, 2)

    def test_this_machine(self):
        with tempfile.TemporaryDirectory() as home:
            r = subprocess.run([program], capture_output=True, text=True, timeout=60, cwd=home, env={"HOME": home, "PATH": ""})
            self.assertEqual(os.listdir(home), [])
        said = dict(line.split("=", 1) for line in r.stdout.splitlines())
        self.assertNotIn("INCONSISTENT", said["RESULT"], r.stdout)
        self.assertRegex(said["EVIDENCE"], "^linux-")
        if said["EVIDENCE"] != "linux-physical":
            self.assertEqual(said["PHYSICAL_HARDWARE"], "no" if "unknown" not in said["EVIDENCE"] else "unknown")
        if len(socket.gethostname()) > 3:
            self.assertNotIn(socket.gethostname(), r.stdout)


if __name__ == "__main__":
    unittest.main()
