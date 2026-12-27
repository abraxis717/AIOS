import os
import tempfile
import unittest

from dataclasses import replace
from unittest.mock import patch

from controller import Target

from linux_device import (
    DeviceError,
    KernelIdentity,
    inspect_descriptor,
    validate_kernel_identity,
)


def identity():
    return KernelIdentity(
        major=8,
        minor=48,
        capacity=5_000_000_000,
        sector_size=512,
        read_only=False,
        disk_sequence=123,
    )


def target():
    return Target(
        device="/dev/fixture",
        model="Fixture",
        serial="FIXTURE-001",
        capacity=5_000_000_000,
        sector_size=512,
        external=True,
        mounted=False,
        protected=False,
        read_only=False,
    )


class KernelIdentityTests(unittest.TestCase):

    def test_exact_identity(self):
        self.assertTrue(
            validate_kernel_identity(
                identity(), identity(), target()
            )
        )

    def test_changed_major(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                replace(identity(), major=9),
                target(),
            )

    def test_changed_minor(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                replace(identity(), minor=49),
                target(),
            )

    def test_device_replacement(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                replace(
                    identity(), disk_sequence=124
                ),
                target(),
            )

    def test_changed_capacity(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                replace(
                    identity(), capacity=6_000_000_000
                ),
                target(),
            )

    def test_plan_capacity_mismatch(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                identity(),
                replace(
                    target(), capacity=6_000_000_000
                ),
            )

    def test_plan_sector_mismatch(self):
        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                identity(),
                identity(),
                replace(target(), sector_size=4096),
            )

    def test_read_only(self):
        value = replace(
            identity(), read_only=True
        )

        with self.assertRaises(DeviceError):
            validate_kernel_identity(
                value, value, target()
            )

    def test_regular_file_refusal(self):
        with tempfile.TemporaryFile() as f:
            with self.assertRaises(DeviceError):
                inspect_descriptor(f.fileno())

    def test_character_device_refusal(self):
        fd = os.open("/dev/null", os.O_RDONLY)

        try:
            with self.assertRaises(DeviceError):
                inspect_descriptor(fd)
        finally:
            os.close(fd)

    def test_ioctl_failure_propagates(self):
        from linux_device import ioctl_value

        with patch(
            "linux_device.fcntl.ioctl",
            side_effect=OSError("unsupported ioctl"),
        ):
            with self.assertRaises(OSError):
                ioctl_value(123, 0, "=Q")


if __name__ == "__main__":
    unittest.main()
