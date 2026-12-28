"""Integrated Linux deployment backend.

Qualification is restricted to privately created loop
devices. Physical deployment remains disabled.
"""

import json
import os
import stat
import subprocess
import time

from pathlib import Path

from bundle import verify_bundle, deployment_geometry
from controller import canonical_digest
from linux_device import inspect_descriptor, inspect_path
from transfer import open_payload, hash_region
from transfer import transfer, write_all
from persistence import inspect_superblock
from gpt import serialize


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def command(*args):
    print("EXEC:", " ".join(map(str, args)), flush=True)

    subprocess.run(
        list(map(str, args)),
        check=True,
    )


class LinuxFixtureAdapter:

    def __init__(self, bundle, fixture, capacity):
        self.bundle = Path(bundle).resolve()
        self.fixture = Path(fixture).resolve()
        self.capacity = capacity
        self.payloads = {}
        self.fd = None
        self.device = None
        self.identity = None
        self.regions = []
        self.parts = []
        self.partition_paths = {}
        self.fixture_created = False

    def preflight(self, plan, phrase):
        require(
            os.geteuid() == 0,
            "Qualification requires root",
        )

        require(
            phrase == "QUALIFY-LOOP-ONLY",
            "Invalid fixture authorization",
        )

        require(
            not self.fixture.exists(),
            "Fixture already exists",
        )

        self.manifest = verify_bundle(self.bundle)

        require(
            canonical_digest(self.manifest)
            == plan["manifest_sha256"],
            "Authorized manifest mismatch",
        )

        self.parts = deployment_geometry(
            self.capacity, self.manifest["schema"], 512
        )["partitions"]

        for role in ("efi", "system"):
            spec = self.manifest["payloads"][role]

            fd = open_payload(
                self.bundle / spec["file"],
                spec["bytes"],
            )

            self.payloads[role] = fd

            require(
                hash_region(
                    fd, 0, spec["bytes"],
                    "PREFLIGHT " + role,
                ) == spec["sha256"],
                "Payload integrity mismatch",
            )

        print("ALL_PAYLOADS_PREVERIFIED=PASS")

    def check_backing(self):
        require(
            self.device is not None,
            "No fixture device",
        )

        name = Path(self.device).name

        require(
            name.startswith("loop")
            and name[4:].isdigit(),
            "Non-loop target refused",
        )

        info = os.stat(self.device)

        require(
            stat.S_ISBLK(info.st_mode)
            and os.major(info.st_rdev) == 7,
            "Unexpected block-device identity",
        )

        backing = Path(
            f"/sys/class/block/{name}/loop/backing_file"
        ).read_text().strip()

        require(
            Path(backing).resolve() == self.fixture,
            "Loop backing file changed",
        )

        require(
            inspect_path(self.device) == self.identity,
            "Kernel identity changed",
        )

    def acquire(self):
        with self.fixture.open("xb") as stream:
            self.fixture_created = True
            stream.truncate(self.capacity)

        self.device = subprocess.check_output(
            [
                "losetup", "--find", "--show",
                "--partscan",
                "--sector-size", "512",
                str(self.fixture),
            ],
            text=True,
        ).strip()

        self.identity = inspect_path(self.device)

        self.check_backing()

        require(
            self.identity.capacity == self.capacity
            and self.identity.sector_size == 512
            and not self.identity.read_only,
            "Invalid fixture geometry",
        )

        self.fd = os.open(
            self.device,
            os.O_RDWR | os.O_EXCL
            | os.O_NOFOLLOW | os.O_CLOEXEC,
        )

        require(
            inspect_descriptor(self.fd) == self.identity,
            "Exclusive descriptor identity mismatch",
        )

        print(f"FIXTURE_DEVICE={self.device}")
        print("EXCLUSIVE_ACQUISITION=PASS")

    def publish(self):
        self.check_backing()

        require(
            inspect_descriptor(self.fd) == self.identity,
            "Descriptor identity changed",
        )

        self.regions = serialize(
            self.capacity, self.manifest["schema"]
        )

        for offset, data in self.regions:
            require(
                0 <= offset
                and offset + len(data) <= self.capacity,
                "GPT region exceeds target",
            )

            write_all(self.fd, data, offset)

        os.fsync(self.fd)

        self.verify_gpt()

        for part in self.parts:
            role = part["role"]

            if role not in self.payloads:
                continue

            spec = self.manifest["payloads"][role]

            require(
                part["sectors"] * 512 == spec["bytes"],
                "Payload geometry mismatch",
            )

            transfer(
                self.payloads[role],
                self.fd,
                part["start"] * 512,
                spec["bytes"],
                self.capacity,
                spec["sha256"],
                role.upper(),
            )

        os.fsync(self.fd)

    def verify_gpt(self):
        for offset, data in self.regions:
            require(
                os.pread(self.fd, len(data), offset)
                == data,
                "GPT readback mismatch",
            )

    def synchronize(self):
        self.check_backing()

        os.fsync(self.fd)
        os.close(self.fd)
        self.fd = None

        command("blockdev", "--rereadpt", self.device)
        command("udevadm", "settle", "--timeout=15")

        self.check_backing()

        deadline = time.monotonic() + 15

        while time.monotonic() < deadline:
            if all(
                Path(f"{self.device}p{i}").exists()
                for i in range(1, 4)
            ):
                break

            time.sleep(0.1)

        for index, part in enumerate(self.parts, 1):
            path = f"{self.device}p{index}"

            self.check_partition(path, index, part)

            self.partition_paths[part["role"]] = path

        print("PARTITION_IDENTITY_ARMS=3/3")

    def check_partition(self, path, index, part):
        self.check_backing()

        name = Path(path).name
        sysfs = Path("/sys/class/block") / name

        info = os.stat(path)

        require(
            stat.S_ISBLK(info.st_mode),
            "Partition is not a block device",
        )

        require(
            sysfs.resolve().parent.name
            == Path(self.device).name,
            "Partition parent mismatch",
        )

        require(
            int((sysfs / "partition").read_text())
            == index,
            "Partition index mismatch",
        )

        require(
            int((sysfs / "start").read_text())
            == part["start"],
            "Partition offset mismatch",
        )

        require(
            int((sysfs / "size").read_text())
            == part["sectors"],
            "Partition capacity mismatch",
        )

        identity = inspect_path(path)

        require(
            identity.capacity == part["sectors"] * 512
            and identity.sector_size == 512
            and not identity.read_only,
            "Partition kernel geometry mismatch",
        )

        require(
            not any((sysfs / "holders").iterdir()),
            "Partition has active holders",
        )

        devnum = (
            f"{os.major(info.st_rdev)}:"
            f"{os.minor(info.st_rdev)}"
        )

        for line in Path(
            "/proc/self/mountinfo"
        ).read_text().splitlines():
            require(
                line.split()[2] != devnum,
                "Partition is mounted",
            )

        for line in Path(
            "/proc/swaps"
        ).read_text().splitlines()[1:]:
            fields = line.split()

            if fields:
                require(
                    Path(fields[0]).resolve()
                    != Path(path).resolve(),
                    "Partition is active swap",
                )

    def provision(self):
        part = self.parts[2]
        path = self.partition_paths["data"]

        self.check_partition(path, 3, part)

        size = part["sectors"] * 512

        require(
            size % 4096 == 0,
            "Unaligned persistence geometry",
        )

        print(f"FORMAT_TARGET={path}")
        print(f"FORMAT_BYTES={size}")

        command(
            "mke2fs",
            "-t", "ext4",
            "-m", "0",
            "-b", "4096",
            "-L", "AIOS_PERSIST",
            "-E",
            "nodiscard,lazy_itable_init=1,"
            "lazy_journal_init=0",
            path,
            str(size // 4096),
        )

        self.check_partition(path, 3, part)

        command("e2fsck", "-fn", path)

        print("PERSISTENCE_FSCK=PASS")

    def verify(self):
        self.check_backing()

        for index, part in enumerate(self.parts, 1):
            self.check_partition(
                self.partition_paths[part["role"]],
                index,
                part,
            )

        self.fd = os.open(
            self.device,
            os.O_RDONLY | os.O_EXCL
            | os.O_NOFOLLOW | os.O_CLOEXEC,
        )

        require(
            inspect_descriptor(self.fd) == self.identity,
            "Final descriptor identity mismatch",
        )

        self.verify_gpt()

        for part in self.parts:
            role = part["role"]
            offset = part["start"] * 512
            size = part["sectors"] * 512

            if role in self.payloads:
                expected = self.manifest[
                    "payloads"
                ][role]["sha256"]

                require(
                    hash_region(
                        self.fd, offset, size,
                        "FINAL " + role,
                    ) == expected,
                    "Final payload mismatch",
                )

                print(f"{role.upper()}_CONSERVATION=PASS")

            else:
                result = inspect_superblock(
                    self.fd, offset
                )

                require(
                    result["label"] == "AIOS_PERSIST"
                    and result["blocks"]
                    * result["block_size"] == size,
                    "Persistence verification failed",
                )

                print("PERSISTENCE_GEOMETRY=PASS")

        command("sfdisk", "--verify", self.device)

        print("FINAL_GPT_VERIFICATION=PASS")
        print("KERNEL_IDENTITY_CONSERVATION=PASS")

    def release(self):
        if self.fd is not None:
            os.close(self.fd)
            self.fd = None

        for fd in self.payloads.values():
            os.close(fd)

        self.payloads.clear()

        if self.device is not None:
            self.check_backing()

            command("losetup", "--detach", self.device)
            command("udevadm", "settle", "--timeout=15")

            self.device = None

        if self.fixture_created:
            self.fixture.unlink()
            self.fixture_created = False

        print("FIXTURE_RELEASE=PASS")
