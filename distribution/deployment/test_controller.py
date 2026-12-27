import unittest
from dataclasses import replace
from unittest.mock import patch

from controller import (
    DeploymentError,
    Target,
    TransferProgress,
    authorization_phrase,
    canonical_digest,
    validate_authorization,
)


def target():
    return Target(
        device="fixture-device",
        model="Fixture SSD",
        serial="FIXTURE-001",
        capacity=250148290560,
        sector_size=512,
        external=True,
        mounted=False,
        protected=False,
        read_only=False,
    )


def plan():
    from dataclasses import asdict

    value = {
        "target": asdict(target()),
        "geometry": {"fixture": True},
        "destructive": True,
    }

    value["plan_sha256"] = canonical_digest(value)

    return value


class TargetTests(unittest.TestCase):
    def test_valid(self):
        target().validate()

    def test_internal(self):
        with self.assertRaises(DeploymentError):
            replace(target(), external=False).validate()

    def test_mounted(self):
        with self.assertRaises(DeploymentError):
            replace(target(), mounted=True).validate()

    def test_protected(self):
        with self.assertRaises(DeploymentError):
            replace(target(), protected=True).validate()

    def test_read_only(self):
        with self.assertRaises(DeploymentError):
            replace(target(), read_only=True).validate()

    def test_small(self):
        with self.assertRaises(DeploymentError):
            replace(target(), capacity=1024).validate()

    def test_4k(self):
        with self.assertRaises(DeploymentError):
            replace(target(), sector_size=4096).validate()

    def test_missing_serial(self):
        with self.assertRaises(DeploymentError):
            replace(target(), serial="").validate()

    def test_invalid_flag(self):
        with self.assertRaises(DeploymentError):
            replace(target(), external="false").validate()

    def test_unaligned(self):
        with self.assertRaises(DeploymentError):
            replace(target(), capacity=2000000001).validate()


class AuthorizationTests(unittest.TestCase):
    def test_valid(self):
        p = plan()

        self.assertTrue(
            validate_authorization(
                p, authorization_phrase(p), target()
            )
        )

    def test_wrong_phrase(self):
        with self.assertRaises(DeploymentError):
            validate_authorization(plan(), "YES", target())

    def test_changed_serial(self):
        p = plan()

        with self.assertRaises(DeploymentError):
            validate_authorization(
                p,
                authorization_phrase(p),
                replace(target(), serial="DIFFERENT"),
            )

    def test_changed_mount_state(self):
        p = plan()

        with self.assertRaises(DeploymentError):
            validate_authorization(
                p,
                authorization_phrase(p),
                replace(target(), mounted=True),
            )

    def test_modified_plan(self):
        p = plan()
        phrase = authorization_phrase(p)
        p["geometry"]["fixture"] = False

        with self.assertRaises(DeploymentError):
            validate_authorization(p, phrase, target())


class ProgressTests(unittest.TestCase):
    def test_completion(self):
        messages = []
        p = TransferProgress(100, "fixture", messages.append)
        p.update(100)

        self.assertIn("100.00%", messages[-1])

    def test_overflow(self):
        p = TransferProgress(100, "fixture")

        with self.assertRaises(DeploymentError):
            p.update(101)

    def test_regression(self):
        p = TransferProgress(100, "fixture")
        p.update(50)

        with self.assertRaises(DeploymentError):
            p.update(49)


if __name__ == "__main__":
    unittest.main()
