import unittest

from dataclasses import asdict, replace

from controller import (
    Target,
    canonical_digest,
    authorization_phrase,
)

from linux_device import KernelIdentity

from authorization import (
    bind_kernel,
    validate_bound_plan,
)


def fixture():
    target = Target(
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

    kernel = KernelIdentity(
        major=8,
        minor=48,
        capacity=target.capacity,
        sector_size=512,
        read_only=False,
        disk_sequence=123,
    )

    plan = {
        "schema": 1,
        "operation": "deploy-aios-usb",
        "target": asdict(target),
        "destructive": True,
    }

    plan["plan_sha256"] = canonical_digest(plan)

    return target, kernel, plan


class AuthorizationTests(unittest.TestCase):

    def test_kernel_binding_changes_digest(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        self.assertNotEqual(
            plan["plan_sha256"],
            bound["plan_sha256"],
        )

    def test_exact_authorization(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        self.assertEqual(
            validate_bound_plan(
                bound,
                authorization_phrase(bound),
                target,
                kernel,
            ),
            kernel,
        )

    def test_old_phrase_refused(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        with self.assertRaises(RuntimeError):
            validate_bound_plan(
                bound,
                authorization_phrase(plan),
                target,
                kernel,
            )

    def test_device_replacement_refused(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        with self.assertRaises(RuntimeError):
            validate_bound_plan(
                bound,
                authorization_phrase(bound),
                target,
                replace(
                    kernel,
                    disk_sequence=124,
                ),
            )

    def test_kernel_tampering_refused(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        phrase = authorization_phrase(bound)

        bound["kernel_identity"][
            "disk_sequence"
        ] = 999

        with self.assertRaises(RuntimeError):
            validate_bound_plan(
                bound, phrase, target, kernel
            )

    def test_mounted_target_refused(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        with self.assertRaises(RuntimeError):
            validate_bound_plan(
                bound,
                authorization_phrase(bound),
                replace(target, mounted=True),
                kernel,
            )

    def test_double_binding_refused(self):
        target, kernel, plan = fixture()

        bound = bind_kernel(plan, kernel)

        with self.assertRaises(RuntimeError):
            bind_kernel(bound, kernel)

    def test_original_digest_tampering(self):
        target, kernel, plan = fixture()

        plan["destructive"] = False

        with self.assertRaises(RuntimeError):
            bind_kernel(plan, kernel)


if __name__ == "__main__":
    unittest.main()
