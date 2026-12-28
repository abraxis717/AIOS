import copy
import hashlib
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest

from contextlib import redirect_stdout
from pathlib import Path
from unittest import mock

import compile_iso
import target_plan as tp

from assemble import assemble
from bundle import LAYOUTS, BundleError, Layout, validate_manifest, verify_bundle
from provenance import verify_target

HERE = Path(__file__).resolve().parent
LISTS = HERE.parent / "arch/archiso/packages"
IMAGE_BUILD = HERE.parent / "arch/scripts/image_build.sh"


def fact(value, **more):
    return dict(state="reported", value=value, source="test", scope="hardware", **more)


def machine(devices, architecture="x86_64", system="linux", virtual=0, **header):
    """An inventory with (kind, vendor, device, driver) on a bus each, in the order given."""
    nodes = [dict(id=0, kind="machine", key="machine", facts={
        "machine.architecture": fact(architecture), "os.name": fact(system),
        "machine.virtual": fact(virtual), "pci.functions": fact(len(devices))})]
    nodes.append({"id": 1, "in": 0, "kind": "pci-root", "key": "pci0000:00", "facts": {}})
    for i, (kind, vendor, device, driver, *address) in enumerate(devices):
        key = address[0] if address else f"0000:{i + 1:02x}:00.0"
        base = {"gpu": 0x030000, "accelerator": 0x120000, "network": 0x020000, "bridge": 0x060400}[kind]
        nodes.append({"id": len(nodes), "in": 1, "kind": "pci-function", "key": key, "facts": {
            "pci.vendor": fact(vendor), "pci.device": fact(device), "pci.class": fact(base)}})
        if kind in ("gpu", "accelerator"):
            nodes.append({"id": len(nodes), "in": len(nodes) - 1, "kind": kind, "key": key, "facts": {
                "gpu.driver": fact(driver) if driver else dict(state="unavailable", source="driver", scope="boot", reason="none is bound"),
                "gpu.nature": fact("hardware")}})
    return dict(dict(schema="aios-inventory", version=1, fingerprint="0" * 16, recorded=False, changing=False,
                     truncated=[], nodes=nodes, relations=[]), **header)


INTEL = ("gpu", 0x8086, 0x8A5A, "i915")
AMD = ("gpu", 0x1002, 0x73DF, "amdgpu")
CARD = ("network", 0x15B3, 0x1017, "mlx5_core")


class TargetPlanTests(unittest.TestCase):

    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.policy = tp.load_policy()

    def plan(self, inventory, profile="desktop"):
        data = inventory if isinstance(inventory, bytes) else json.dumps(inventory).encode()
        plan = tp.derive(tp.Snapshot(data), *self.policy, profile, "imported")
        return tp.check_plan(plan, *self.policy)

    def refused(self, inventory, words):
        with self.assertRaisesRegex(tp.PlanError, words):
            self.plan(inventory)

    def lists(self, profile):
        names = {"core": ["core"], "desktop": ["core", "desktop"], "extended": ["core", "desktop", "extended"]}[profile]
        path = self.root / ("list-" + profile)
        path.write_text("".join((LISTS / n).read_text() for n in names))
        return path

    # --- what follows from a machine

    def test_two_targets_differ_where_the_image_is_composed(self):
        intel, amd = self.plan(machine([INTEL])), self.plan(machine([AMD, AMD, CARD]))
        listed = self.lists("desktop")
        before = listed.read_text()
        self.assertEqual(tp.compose(intel, "desktop", listed), ["vulkan-icd-loader", "vulkan-intel", "aios-vulkan"])
        self.assertEqual(tp.compose(amd, "desktop", listed), ["linux-firmware-mellanox", "vulkan-icd-loader", "vulkan-radeon", "aios-vulkan"])
        self.assertEqual(listed.read_text(), before)
        self.assertEqual((intel["modules"], amd["modules"]), (["i915", "xe"], ["amdgpu", "mlx4_core", "mlx5_core", "radeon"]))
        self.assertEqual([(d["device"], d["count"]) for d in amd["devices"]], [("0x73df", 2), ("0x1017", 1)])
        self.assertNotEqual(intel["digest"], amd["digest"])
        self.assertEqual(intel["unknown"], [])

    def test_portable_adds_nothing(self):
        plan = tp.check_plan(tp.portable(*self.policy, "desktop"), *self.policy)
        for profile in tp.PROFILES:
            p = tp.portable(*self.policy, profile)
            self.assertEqual(tp.compose(p, profile, self.lists(profile)), [])
        self.assertNotIn("evidence", plan)

    def test_what_an_image_has_already_is_not_added(self):
        plan = self.plan(machine([INTEL, CARD]), "extended")
        self.assertEqual(tp.compose(plan, "extended", self.lists("extended")), ["vulkan-icd-loader", "aios-vulkan"])
        core = self.plan(machine([INTEL, CARD]), "core")
        self.assertEqual((core["groups"], core["packages"]), (["mellanox-network"], ["linux-firmware-mellanox"]))
        with self.assertRaisesRegex(tp.PlanError, "for the core image"):
            tp.compose(core, "desktop", self.lists("desktop"))

    def test_same_plan_whatever_the_order_and_the_moment(self):
        one = machine([INTEL, AMD, CARD])
        two = machine([CARD, AMD, INTEL])
        for node in two["nodes"]:       # what changes by itself, and other bus numbers
            node["facts"]["pci.link_speed"] = fact(2500)
            node["facts"]["memory.available_bytes"] = fact(7)
        two["fingerprint"] = "f" * 16
        a, b = self.plan(one), self.plan(two)
        self.assertEqual(a["digest"], b["digest"])
        self.assertNotEqual(a["evidence"], b["evidence"])
        again = json.loads(json.dumps(a, indent=1))
        self.assertEqual(tp.check_plan(again, *self.policy)["digest"], a["digest"])

    def test_what_is_not_known_is_said(self):
        for inventory, word in (
            (machine([("gpu", 0x8086, 1, None)]), "driver-unbound"),
            (machine([("gpu", 0x8086, 1, "vfio-pci")]), "driver-other"),
            (machine([("gpu", 0x1A03, 0x2000, "ast")]), "device-unmatched"),
            (machine([INTEL], system="darwin"), "source-not-linux"),
            (machine([INTEL], virtual=1), "source-virtual"),
            (machine([INTEL], recorded=True), "source-recorded"),
            (machine([INTEL], truncated=["processors"]), "processors-cut"),
        ):
            self.assertEqual(self.plan(inventory)["unknown"], [word])
        platform = machine([])
        platform["nodes"].append({"id": 2, "in": 0, "kind": "platform-device", "key": "gpu.0", "facts": {}})
        platform["nodes"].append({"id": 3, "in": 2, "kind": "gpu", "key": "gpu.0", "facts": {}})
        self.assertEqual(self.plan(platform)["unknown"], ["device-unidentified"])
        platform["nodes"][3]["facts"]["gpu.nature"] = fact("firmware-framebuffer")
        self.assertEqual(self.plan(platform)["unknown"], [])

    def test_a_mac_is_not_the_virtual_machine_on_it(self):
        mac = self.plan(machine([("gpu", 0x8086, 0x8A5A, "AppleIntelICLGraphics")], system="darwin"))
        guest = self.plan(machine([], virtual=1))
        self.assertEqual((mac["groups"], mac["unknown"], mac["evidence"]["virtual"]), (["intel-graphics"], ["source-not-linux"], False))
        self.assertEqual((guest["groups"], guest["unknown"], guest["evidence"]["virtual"]), ([], ["source-virtual"], True))

    # --- what is refused

    def test_refused_inventories(self):
        good = machine([INTEL])
        self.refused(b"", "not valid JSON")
        self.refused(b"[" * 100000, "not valid JSON")
        self.refused(b" " * (tp.SNAPSHOT_BYTES + 1), "longer than")
        self.refused(b'{"schema":"aios-inventory","schema":"x"}', "twice")
        self.refused(json.dumps(good).replace('"version": 1', '"version": 1.0').encode(), "whole numbers")
        self.refused(json.dumps(good).replace('"version": 1', '"version": 2').encode(), "version")
        self.refused(json.dumps(good).replace('"version": 1', '"version": NaN').encode(), "whole numbers")
        self.refused(json.dumps(good).replace('"version": 1', '"version": ' + "9" * 5000).encode(), "too long")
        self.refused(machine([INTEL], truncated=["pci"]), "incomplete")
        self.refused(machine([INTEL], truncated=["graphics"]), "incomplete")
        self.refused(machine([INTEL], truncated=["time"]), "incomplete")
        self.refused(machine([INTEL], truncated=["what"]), "header")
        self.refused(machine([INTEL], changing=True), "came or went")
        self.refused(machine([INTEL], architecture="aarch64"), "no image")
        self.refused(machine([INTEL], architecture="x86_64; rm -rf /"), "no image")
        self.refused(machine([INTEL], system="plan9"), "does not know")
        self.refused(machine([("gpu", 0x8086, i, "i915") for i in range(65)]), "more devices")
        for change, words in (
            (lambda n: n[3].update({"in": 3}), "earlier"),
            (lambda n: n[2].update({"in": 3}), "earlier"),
            (lambda n: n[3].update(id=2), "double"),
            (lambda n: n[0].update({"in": 0}), "earlier"),
            (lambda n: n.append(dict(n[2], id=4)), "same unit twice"),
            (lambda n: n[2]["facts"]["pci.vendor"].pop("value"), "does not fit"),
            (lambda n: n[2]["facts"]["pci.vendor"].update(state="denied"), "does not fit"),
            (lambda n: n[2]["facts"]["pci.vendor"].update(state="certain"), "without a state"),
            (lambda n: n[2]["facts"]["pci.vendor"].update(value=True), "does not fit"),
            (lambda n: n[0]["facts"].pop("machine.architecture"), "which architecture"),
            (lambda n: n[0]["facts"].pop("pci.functions"), "does not list PCI"),
        ):
            bad = copy.deepcopy(good)
            change(bad["nodes"])
            self.refused(bad, words)
        bad = copy.deepcopy(good)
        bad["relations"] = [{"kind": "shares", "from": 0, "to": 99}]
        self.refused(bad, "nowhere")

    # --- an inventory held against itself

    FIXTURES = HERE.parents[1] / "tests/fixtures/targets"

    def without(self, inventory, number):
        """The same without one node that has nothing below it; the others close the gap."""
        cut = copy.deepcopy(inventory)
        cut["nodes"] = [n for n in cut["nodes"] if n["id"] != number]
        for i, node in enumerate(cut["nodes"]):
            self.assertNotEqual(node.get("in"), number)
            node["id"] = i
            if node.get("in", 0) > number:
                node["in"] -= 1
        return cut

    def test_a_graphics_device_that_was_left_out_is_not_absent(self):
        whole = json.loads((self.FIXTURES / "intel-notebook.json").read_text())
        plan = self.plan(whole)
        self.assertEqual((plan["groups"], plan["unknown"]), (["intel-graphics"], []))
        self.assertEqual(plan["digest"], "6bfe0d44c6b13ff6e68022f2f46b9fc03589e225bbd2637ed93e58f1ae7eab25")
        # What the boot check, which is written in C, is tested with.
        self.assertEqual(json.loads((self.FIXTURES / "intel-notebook.plan").read_text()), plan)
        cut = self.without(whole, 3)
        self.assertEqual([n["kind"] for n in cut["nodes"]], ["machine", "pci-root", "pci-function", "pci-function"])
        self.refused(cut, "is on the bus and is not described")
        source, out = self.root / "cut.json", self.root / "plan.json"
        source.write_text(json.dumps(cut))
        for more in (["--output", out], ["--dry-run"]):
            r = self.run_it("plan", "--target-snapshot", source, *more)
            self.assertEqual((r.returncode, r.stdout, out.exists()), (1, "", False))
        # Another system may list the device on the bus and describe it nowhere: said, and no plan is complete.
        cut["nodes"][0]["facts"]["os.name"]["value"] = "darwin"
        plan = self.plan(cut)
        self.assertEqual((plan["groups"], plan["unknown"]), (["intel-graphics"], ["device-undescribed", "source-not-linux"]))

    def test_counts_and_nodes_agree(self):
        good = machine([INTEL, CARD])
        for count in (0, 1, 3, 1 << 40):
            for system in ("linux", "darwin"):
                bad = machine([INTEL, CARD], system=system)
                bad["nodes"][0]["facts"]["pci.functions"] = fact(count)
                self.refused(bad, "counts [0-9]+ PCI functions and lists 2")
        self.refused(self.without(good, 4), "counts 2 PCI functions and lists 1")
        for count, right in ((1, True), (0, False), (2, False)):
            some = copy.deepcopy(good)
            some["nodes"][0]["facts"]["graphics.gpus"] = fact(count)
            if right:
                self.assertEqual(self.plan(some)["digest"], self.plan(good)["digest"])
            else:
                self.refused(some, "graphics processors and lists 1")
        denied = copy.deepcopy(good)
        denied["nodes"][0]["facts"]["pci.functions"] = dict(state="denied", source="bus/pci/devices", scope="boot", reason="no")
        self.refused(denied, "does not list PCI")

    def test_devices_are_where_they_can_be(self):
        good = machine([INTEL, ("bridge", 0x8086, 1, None)])
        for change, words in (
            (lambda n: n[3].update(key="0000:09:00.0"), "another address"),
            (lambda n: n[3].update({"in": 0}), "on nothing that could carry it"),
            (lambda n: n[3].update({"in": 1}), "on nothing that could carry it"),
            (lambda n: n[3].update(kind="accelerator"), "something else"),
            (lambda n: n[4].update({"in": 3}), "not a bus"),
            (lambda n: n[4].update({"in": 2, "key": n[2]["key"]}), "two PCI functions have one address"),
            (lambda n: n[4].update(key="02.0"), "no address"),
            (lambda n: n.append({"id": 5, "in": 2, "kind": "accelerator", "key": n[2]["key"], "facts": {}}), "described twice"),
            (lambda n: n.append({"id": 5, "in": 4, "kind": "connector", "key": "DP-1", "facts": {}}), "belongs to no device"),
        ):
            bad = copy.deepcopy(good)
            change(bad["nodes"])
            self.refused(bad, words)
        bad = copy.deepcopy(good)
        bad["relations"] = [{"kind": "function", "from": 2, "to": 3}]
        self.refused(bad, "a part of a PCI device is none")

    def test_machines_that_only_look_odd(self):
        # Without graphics, and without PCI.
        for headless in (machine([CARD, ("bridge", 0x8086, 1, None)]), machine([])):
            self.assertEqual((self.plan(headless)["unknown"], headless["nodes"][0]["facts"].get("graphics.gpus")), ([], None))
        # One board with a display controller, its sound, and a second controller; two entries of one device.
        board = machine([("gpu", 0x1002, 0x73DF, "amdgpu", "0000:03:00.0"), ("bridge", 0x1002, 0xAB28, None, "0000:03:00.1"),
                         ("gpu", 0x1002, 0x73DF, "amdgpu", "0000:03:00.2"), AMD])
        board["nodes"][4]["facts"]["pci.class"] = fact(0x040300)
        board["nodes"] += [{"id": 9 + i, "in": 3, "kind": "endpoint", "key": k, "facts": {}} for i, k in enumerate(("card0", "renderD128"))]
        board["relations"] = [{"kind": "function", "from": 4, "to": 2}, {"kind": "virtual", "from": 5, "to": 2}]
        plan = self.plan(board)
        self.assertEqual(([d["count"] for d in plan["devices"]], plan["unknown"]), ([3], []))
        # A display controller of the 3D kind, and a picture of the firmware on a device whose driver is missing.
        other = machine([("gpu", 0x8086, 0x8A5A, "xe")])
        other["nodes"][2]["facts"]["pci.class"] = fact(0x030200)
        self.assertEqual(self.plan(other)["groups"], ["intel-graphics"])
        other["nodes"][3]["facts"].update({"gpu.nature": fact("firmware-framebuffer"), "gpu.driver": fact("simple-framebuffer")})
        plan = self.plan(other)
        self.assertEqual((plan["groups"], plan["unknown"]), (["intel-graphics"], ["driver-other"]))

    def test_evidence_that_is_missing_is_named(self):
        silent = machine([("bridge", 0x8086, 1, None)])
        silent["nodes"][2]["facts"]["pci.class"] = dict(state="denied", source="class", scope="hardware", reason="no")
        self.assertEqual(self.plan(silent)["unknown"], ["function-unclassified"])
        silent["nodes"][2]["facts"]["pci.class"] = fact(1 << 24)
        self.assertEqual(self.plan(silent)["unknown"], ["function-unclassified"])
        card = machine([CARD])
        del card["nodes"][2]["facts"]["pci.vendor"]
        self.assertEqual(self.plan(card)["unknown"], ["network-unidentified"])
        for state, unknown in (("denied", ["graphics-unreadable"]), ("unavailable", [])):     # no list at all: no driver has registered
            some = machine([INTEL])
            some["nodes"][0]["facts"]["graphics.drm"] = dict(state=state, source="class/drm", scope="boot", reason="no")
            self.assertEqual(self.plan(some)["unknown"], unknown)

    def test_text_of_an_inventory_gets_nowhere(self):
        evil = machine([("gpu", 0x8086, 0x8A5A, "$(touch /tmp/x)", "../../etc/passwd")])
        with self.assertRaises(tp.PlanError) as refusal:
            self.plan(evil)
        self.assertNotIn("passwd", str(refusal.exception))
        evil["nodes"][0]["facts"]["os.name"]["value"] = "darwin"        # which has names that are no addresses
        evil["nodes"][0]["facts"]["cpu.model"] = fact("evil-package")
        evil["nodes"][2]["facts"]["packages"] = fact("evil-package")
        text = json.dumps(self.plan(evil))
        for word in ("touch", "passwd", "evil"):
            self.assertNotIn(word, text)
        evil["nodes"][2]["facts"]["pci.vendor"]["value"] = "0x8086 evil"
        self.assertEqual(self.plan(evil)["unknown"], ["device-unidentified", "source-not-linux"])
        evil["nodes"][2]["facts"]["pci.vendor"]["value"] = -1
        self.assertEqual(self.plan(evil)["unknown"], ["device-unidentified", "source-not-linux"])

    def test_edited_plans_are_refused(self):
        good = self.plan(machine([INTEL]))
        self.assertEqual(tp.check_plan(copy.deepcopy(good), *self.policy), good)

        def edited(change):
            plan = copy.deepcopy(good)
            change(plan)
            # Also with a digest that fits to the edit.
            for sign in (False, True):
                if sign:
                    plan["digest"] = hashlib.sha256(tp.canonical({k: v for k, v in plan.items() if k not in ("digest", "evidence")})).hexdigest()
                with self.assertRaises(tp.PlanError):
                    tp.check_plan(plan, *self.policy)

        edited(lambda p: p["packages"].append("evil"))
        edited(lambda p: p["own_packages"].append("aios-cuda"))
        edited(lambda p: p["modules"].append("../x"))
        edited(lambda p: p["groups"].append("amd-graphics"))
        edited(lambda p: p.update(hook="sh -c x"))
        edited(lambda p: p["devices"][0].update(vendor="0x8086;x"))
        edited(lambda p: p["devices"][0].update(count=True))
        edited(lambda p: p["devices"][0].update(modules=["nvidia"]))
        edited(lambda p: p["devices"].append(p["devices"][0]))
        edited(lambda p: p["target"].update(architecture="aarch64"))
        edited(lambda p: p.update(mode="portable"))
        edited(lambda p: p.update(unknown=["anything"]))
        edited(lambda p: p.update(policy_sha256="0" * 64))
        edited(lambda p: p.update(version=True))
        edited(lambda p: p["evidence"]["addresses"].update({"gpu-0x8086-0x8a5a": ["../x"]}))
        edited(lambda p: p["evidence"].update(host="name"))

    def test_policy_only_adds_what_is_free_and_known(self):
        policy, _ = self.policy
        words = json.dumps(policy["groups"])
        self.assertNotIn("nvidia-utils", words)
        self.assertNotIn("aios-cuda", words)
        broken = copy.deepcopy(policy)
        broken["groups"]["intel-graphics"]["packages"] = ["x y"]
        path = self.root / "policy.json"
        path.write_text(json.dumps(broken))
        with self.assertRaisesRegex(tp.PlanError, "a name in"):
            tp.load_policy(path)

    # --- the command

    def run_it(self, *arguments, **more):
        return subprocess.run([sys.executable, "-B", str(HERE / "target_plan.py"), *map(str, arguments)], capture_output=True, text=True, **more)

    def test_nothing_is_written_if_the_target_is_wrong(self):
        out = self.root / "plan.json"
        bad = self.root / "bad.json"
        bad.write_text(json.dumps(machine([INTEL], architecture="riscv64")))
        for source in (bad, self.root / "missing.json"):
            r = self.run_it("plan", "--target-snapshot", source, "--output", out)
            self.assertEqual((r.returncode, out.exists()), (1, False))
            self.assertIn("AIOS TARGET ERROR", r.stderr)
        r = self.run_it("plan", "--target-host", "--collector", "/bin/false", "--output", out)
        self.assertEqual((r.returncode, out.exists()), (1, False))
        r = self.run_it("plan", "--target-host", "--collector", self.root / "none", "--output", out)
        self.assertEqual((r.returncode, out.exists()), (1, False))
        self.assertEqual(self.run_it("plan", "--output", out).returncode, 2)

    def test_command_from_pipe_to_package_list(self):
        out, text = self.root / "plan.json", json.dumps(machine([AMD]))
        r = self.run_it("plan", "--target-snapshot", "-", "--output", out, input=text)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("VALID", self.run_it("verify", out).stdout)
        dry = self.run_it("plan", "--target-snapshot", "-", "--dry-run", input=text)
        self.assertEqual(json.loads(dry.stdout), json.loads(out.read_text()))
        self.assertEqual(self.run_it("plan", "--target-snapshot", "-", "--output", out, input=text).returncode, 1)
        r = self.run_it("compose", out, "--profile", "desktop", "--package-list", self.lists("desktop"))
        self.assertEqual(r.stdout.split(), ["vulkan-icd-loader", "vulkan-radeon", "aios-vulkan"])
        # The place where the image is composed asks exactly this.
        self.assertIn('compose "$plan" --policy target/policy.json --profile "$kind" --package-list packages.x86_64', IMAGE_BUILD.read_text())

    def test_every_image_says_what_it_was_made_for(self):
        plan, file = self.plan(machine([INTEL])), self.root / "p.json"
        file.write_text(json.dumps(plan))
        note = json.loads(self.run_it("note", file, "--profile", "desktop").stdout)
        self.assertEqual((note["mode"], note["plan_digest"], note["plan_file_sha256"]), ("target", plan["digest"], hashlib.sha256(file.read_bytes()).hexdigest()))
        plain = json.loads(self.run_it("note", "--profile", "core").stdout)
        self.assertEqual((plain["mode"], plain["profile"], plain["plan_digest"], plain["plan_file_sha256"]), ("portable", "core", None, None))
        file.write_text(json.dumps(tp.portable(*self.policy, "desktop")))
        self.assertEqual(json.loads(self.run_it("note", file, "--profile", "desktop").stdout), dict(plain, profile="desktop"))
        self.assertEqual(self.run_it("note", file, "--profile", "core").returncode, 1)
        self.assertIn('note ${plan:+"$plan"}', IMAGE_BUILD.read_text())

    def test_collector_is_bounded(self):
        script = self.root / "endless"
        script.write_text("#!/bin/sh\nexec cat /dev/zero\n")
        script.chmod(0o755)
        with self.assertRaisesRegex(tp.PlanError, "longer|more than"):
            tp.collect(str(script))

    # --- a finished image, and the wheel

    def release(self, packages=(), modules=(), **more):
        directory = Path(tempfile.mkdtemp(dir=self.root))
        build = dict(profile="desktop", image="aios-0.10.0-x86_64.iso", **more)
        if modules is not None:
            build["target_modules"] = list(modules)
        (directory / "build.json").write_text(json.dumps(build))
        (directory / "packages.txt").write_text("# name\n" + "".join(p + "\t1\t2\tx\n" for p in packages))
        (directory / "SHA256SUMS").write_text("".join(
            f"{hashlib.sha256((directory / n).read_bytes()).hexdigest()}  {n}\n" for n in ("build.json", "packages.txt")))
        return directory

    def test_existing_images(self):
        plan, file = self.plan(machine([INTEL])), self.root / "p.json"
        file.write_text(json.dumps(plan))
        needs = plan["packages"] + plan["own_packages"]
        self.assertEqual(tp.compare(plan, self.release(needs, plan["modules"]))[0], "compatible")
        status, reasons = tp.compare(plan, self.release(["mesa"], plan["modules"]))
        self.assertEqual((status, reasons), ("incompatible", ["package vulkan-icd-loader", "package vulkan-intel", "package aios-vulkan"]))
        self.assertEqual(tp.compare(plan, self.release(needs, None)), ("unknown", ["module i915", "module xe"]))
        with self.assertRaisesRegex(RuntimeError, "build one with this plan"):
            verify_target(self.release(["mesa"], plan["modules"]), file)
        with self.assertRaisesRegex(RuntimeError, "does not prove"):
            verify_target(self.release(needs, None), file)
        # All that the plan asks for is there, and still the image is held against another plan at the start.
        other = self.plan(machine([INTEL, INTEL]))
        self.assertEqual((other["packages"], other["modules"]), (plan["packages"], plan["modules"]))
        for inside, words in ((None, "for no particular machine"), (other, "for plan " + other["digest"])):
            image = self.release(needs, plan["modules"], **({"target": self.built(inside)} if inside else {}))
            self.assertEqual(tp.compare(plan, image)[0], "compatible")
            with self.assertRaisesRegex(RuntimeError, words + ".*plan asked for is " + plan["digest"] + ".*make live-image PLAN="):
                verify_target(image, file)
            self.assertEqual((verify_target(image) or {}).get("plan_digest"), inside and other["digest"])
        target = verify_target(self.release(needs, plan["modules"], target=self.built(plan)), file)
        self.assertEqual((target["image"], target["complete"], target["plan_digest"]), ("built-for-plan", True, plan["digest"]))
        changed = self.release(needs, plan["modules"])
        (changed / "packages.txt").write_text("other")
        with self.assertRaisesRegex(tp.PlanError, "SHA256SUMS"):
            tp.compare(plan, changed)

    def built(self, plan):
        return dict({k: plan[k] for k in ("schema", "version", "policy_sha256", "packages", "own_packages", "modules", "unknown")}, plan_digest=plan["digest"])

    def test_manifest(self):
        self.assertIsNone(verify_target(self.release()))
        plan = self.plan(machine([INTEL], virtual=1))
        needs = plan["packages"] + plan["own_packages"]
        directory = self.release(needs, plan["modules"], target=self.built(plan))
        target = verify_target(directory)
        self.assertEqual((target["image"], target["complete"], target["unknown"]), ("built-for-plan", False, ["source-virtual"]))
        file = self.root / "p.json"
        file.write_text(json.dumps(plan))
        self.assertEqual(verify_target(directory, file), target)
        other = self.root / "portable.json"
        other.write_text(json.dumps(tp.portable(*self.policy, "desktop")))
        self.assertIsNone(verify_target(self.release(), other))
        with self.assertRaisesRegex(RuntimeError, "portable"):
            verify_target(directory, other)
        manifest = {"schema": 2, "architecture": "x86_64", "boot_mode": "uefi", "profile": "desktop", "version": "0.10.0", "source_commit": "a" * 40,
                    "minimum_target_bytes": 2_000_000_000, "payloads": {
                        "efi": {"file": "EFI.img", "bytes": 200 << 20, "sha256": "0" * 64}, "system": {"file": "SYSTEM.img", "bytes": 1536 << 20, "sha256": "0" * 64}}}
        validate_manifest(manifest)                       # as before, and no claim
        validate_manifest(dict(manifest, target=target))
        for change in (dict(complete=True), dict(plan_digest="x"), dict(version=2), dict(image="certified"), dict(packages=["a b"]), dict(modules="i915")):
            with self.assertRaises(BundleError):
                validate_manifest(dict(manifest, target=dict(target, **change)))
        # What the first schema could say, and only bundles that have it still do.
        with self.assertRaisesRegex(BundleError, "image"):
            validate_manifest(dict(manifest, target=dict(target, image="compatible")))
        old = dict(manifest, schema=1, payloads=dict(manifest["payloads"], system=dict(manifest["payloads"]["system"], bytes=1 << 30)))
        validate_manifest(dict(old, target=dict(target, image="compatible")))

    def test_assembled_bundle_keeps_the_target(self):
        plan = self.plan(machine([INTEL]))
        target = verify_target(self.release(target=self.built(plan)))
        small = Layout(2, 4096, 8192, 2_000_000_000)
        for name, size in small.payloads.values():
            (self.root / name).write_bytes(b"x" * size)
        with mock.patch.dict(LAYOUTS, {2: small}), redirect_stdout(io.StringIO()):
            for name, given in (("with", target), ("without", None)):
                assemble(self.root / "EFI.img", self.root / "SYSTEM.img", self.root / name, "0.10.0", "a" * 40, given)
                self.assertEqual(verify_bundle(self.root / name).get("target"), given)
            # Whoever changes the claim afterwards changes the checksum of the manifest.
            manifest = (self.root / "with/manifest.json").read_bytes()
            self.assertIn(hashlib.sha256(manifest).hexdigest() + "  manifest.json", (self.root / "with/SHA256SUMS").read_text())
        self.assertNotIn("target", json.loads((self.root / "without/manifest.json").read_text()))

    def test_only_the_target_given_reaches_the_bundle(self):
        # The tools are not run; what the assembler is called with is.
        iso, calls = self.root / "x.iso", []
        iso.write_bytes(b"iso")

        def efi(tree, boot, out):
            (out / "EFI").mkdir(parents=True)
            (out / "EFI/entry.conf").write_text("entry")

        def run(*arguments, capture=False):
            calls.append([str(a) for a in arguments])
            if arguments[0] == "mcopy" and "::*" in arguments:      # reading back what was written
                (arguments[-1] / "EFI").mkdir()
                (arguments[-1] / "EFI/entry.conf").write_text("entry")
            if arguments[0] == "debugfs":
                Path(arguments[2].split()[-1]).write_bytes(b"system")
            return "11111111-2222-3333-4444-555555555555\nReserved block count:     1\nFree blocks:              9\nBlock size:               4096\n"

        with mock.patch.multiple(compile_iso, run=run, extract_iso=lambda *a: (None, None), extract_efi=efi, bind_entries=lambda *a: 1,
                                 make_image=lambda *a: None, prepare_system=lambda *a: hashlib.sha512(b"system").hexdigest(),
                                 stage=lambda *a: None), \
                mock.patch.object(compile_iso.uuid, "uuid4", lambda: "11111111-2222-3333-4444-555555555555"), \
                mock.patch.object(compile_iso.shutil, "disk_usage", lambda p: mock.Mock(free=1 << 40)), redirect_stdout(io.StringIO()) as said:
            for given in ("target.json", None):
                compile_iso.compile_iso(iso, self.root / "out", "0.10.0", "a" * 40, hashlib.sha256(b"iso").hexdigest(), given)
                last = calls[-1]
                self.assertIn("assemble.py", last[1])
                self.assertEqual(last[last.index("--target") + 1:] if "--target" in last else None, [given] if given else None)
            self.assertIn("LAYOUT_SCHEMA=2\nSYSTEM_PARTITION_BYTES=1610612736\nSYSTEM_PAYLOAD_BYTES=0\nSYSTEM_FREE_BYTES=32768\n", said.getvalue())
            # One byte more than the partition has: said before any filesystem is made, and nothing is left.
            def system(tree, out):
                out.mkdir()
                with (out / "airootfs.sfs").open("wb") as f:
                    f.truncate((1536 << 20) + 1)
            compile_iso.prepare_system, before = system, len(calls)
            with self.assertRaisesRegex(RuntimeError, "does not fit: it has 1610612737 bytes, the partition 1610612736"):
                compile_iso.compile_iso(iso, self.root / "out", "0.10.0", "a" * 40, hashlib.sha256(b"iso").hexdigest())
            self.assertFalse([c for c in calls[before:] if c[0] in ("mkfs.ext4", "python3")])
            self.assertEqual(sorted(p.name for p in self.root.iterdir()), ["x.iso"])

    # --- from the collector's own words, if one was built

    @unittest.skipUnless(os.environ.get("AIOS_COLLECTOR"), "AIOS_COLLECTOR names no aiosctl")
    def test_real_collector(self):
        r = self.run_it("plan", "--target-host", "--dry-run")
        if not os.path.isdir("/sys/bus/pci/devices"):      # where packages are built
            self.assertEqual((r.returncode, r.stdout), (1, ""))
            return self.assertIn("does not list PCI devices", r.stderr)
        self.assertEqual(r.returncode, 0, r.stderr)
        plan = json.loads(r.stdout)
        self.assertEqual((plan["mode"], plan["evidence"]["collected"]), ("target", "native"))

    def recorded(self, name, *devices, access="granted"):
        """A tree of files that says it is a machine with (address, vendor, device, driver)."""
        root = self.root / name

        def put(path, text):
            (root / path).parent.mkdir(parents=True, exist_ok=True)
            (root / path).write_text(text)

        put("proc/sys/kernel/arch", "x86_64\n")
        put("proc/sys/kernel/osrelease", "6.0-test\n")
        put("proc/cpuinfo", "flags\t: fpu\n")
        (root / "sys/bus/pci/devices").mkdir(parents=True)
        for i, (address, vendor, device, driver) in enumerate(devices):
            at = f"sys/devices/pci0000:00/{address}"
            for file, text in (("vendor", vendor), ("device", device), ("class", "0x030000")):
                put(f"{at}/{file}", text + "\n")
            (root / "sys/bus/pci/devices" / address).symlink_to(f"../../../devices/pci0000:00/{address}")
            if driver:
                (root / at / "driver").symlink_to(f"/nowhere/{driver}")
                node = f"renderD{128 + i}"
                (root / at / "drm" / node).mkdir(parents=True)
                (root / at / "drm" / node / "device").symlink_to("../..")
                (root / "sys/class/drm").mkdir(parents=True, exist_ok=True)
                (root / "sys/class/drm" / node).symlink_to(f"../../devices/pci0000:00/{address}/drm/{node}")
                put(f"query/{node}/access", access)
        put("usr/lib/modules/6.0-test/modules.dep", "kernel/gpu/i915.ko.zst: x\nkernel/gpu/xe.ko.zst:\n")
        put("usr/lib/modules/6.0-test/modules.builtin", "kernel/fs/ext4/ext4.ko\n")
        return root

    @unittest.skipUnless(os.environ.get("AIOS_COLLECTOR"), "AIOS_COLLECTOR names no aiosctl")
    def test_from_a_machine_to_its_start(self):
        ctl = os.environ["AIOS_COLLECTOR"]
        one = ("0000:00:02.0", "0x8086", "0x8a5a", "i915")
        text = subprocess.run([ctl, "inventory", "--json", "--root", self.recorded("planned", one)], capture_output=True, check=True).stdout
        plan = self.plan(text)
        self.assertEqual((plan["groups"], plan["unknown"], plan["evidence"]["addresses"]), (["intel-graphics"], ["source-recorded"], {"gpu-0x8086-0x8a5a": ["0000:00:02.0"]}))
        file = self.root / "plan.json"
        file.write_text(json.dumps(plan))
        other = ("0000:01:00.0", "0x10de", "0x2684", "nouveau")
        for name, devices, more, verdict, words in (
            ("same", [one], {}, "MATCH", "AS PLANNED  gpu 0000:00:02.0"),
            ("moved", [("0000:03:00.0", *one[1:])], {}, "MATCH", "another bus number"),
            ("gone", [], {}, "DIFFERS", "planned 1, found 0"),
            ("twice", [one, ("0000:04:00.0", *one[1:])], {}, "DIFFERS", "planned 1, found 2"),
            ("new", [one, other], {}, "DIFFERS", r"gpu 0000:01:00.0 \(0x10de:0x2684\): not in the plan"),
            ("swapped", [other], {}, "DIFFERS", "planned 1, found 0"),
            ("unbound", [(*one[:3], None)], {}, "DIFFERS", "no driver is bound"),
            ("passed", [(*one[:3], "vfio-pci")], {}, "DIFFERS", "bound to vfio-pci, which was not planned"),
            ("denied", [one], {"access": "denied"}, "UNKNOWN", "may not open renderD128"),
        ):
            root = self.recorded(name, *devices, **more)
            before = sorted(p for p in root.rglob("*"))
            r = subprocess.run([ctl, "reconcile", "--read-only", "--plan", file, "--root", root], capture_output=True, text=True)
            self.assertRegex(r.stdout, words, name)
            self.assertIn(f"RECONCILE={verdict}\nCHANGES=NONE\n", r.stdout, name)
            self.assertEqual(r.returncode, 0 if verdict == "MATCH" else 1, name)
            self.assertEqual(sorted(root.rglob("*")), before)
        # A virtio card: the function has the driver of the bus, the device below it the one that draws.
        root = self.recorded("virtio", ("0000:00:03.0", "0x1af4", "0x1050", "virtio-pci"))
        (root / "sys/devices/pci0000:00/0000:00:03.0/virtio1").mkdir()
        (root / "sys/devices/pci0000:00/0000:00:03.0/virtio1/driver").symlink_to("/nowhere/virtio_gpu")
        (root / "usr/lib/modules/6.0-test/modules.dep").write_text("kernel/gpu/virtio-gpu.ko.zst:\n")
        text = subprocess.run([ctl, "inventory", "--json", "--root", root], capture_output=True, check=True).stdout
        (self.root / "virtio.json").write_text(json.dumps(self.plan(text)))
        r = subprocess.run([ctl, "reconcile", "--plan", self.root / "virtio.json", "--root", root], capture_output=True, text=True)
        self.assertIn("RECONCILE=MATCH", r.stdout)
        # A kernel without the driver, one whose drivers are not listed, another architecture.
        root = self.recorded("bare", one)
        listed = root / "usr/lib/modules/6.0-test/modules.dep"
        ask = lambda: subprocess.run([ctl, "reconcile", "--plan", file, "--root", root], capture_output=True, text=True).stdout
        listed.write_text("kernel/gpu/i915.ko.zst:\n")
        self.assertIn("DIFFERS  module xe: not in this system", ask())
        listed.unlink()
        self.assertIn("RECONCILE=UNKNOWN", ask())
        (root / "proc/sys/kernel/arch").write_text("aarch64\n")
        self.assertIn("DIFFERS  architecture: planned x86_64, found aarch64", ask())


if __name__ == "__main__":
    unittest.main()
