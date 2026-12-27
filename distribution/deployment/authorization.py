"""Bind deployment authorization to kernel device identity."""

from dataclasses import asdict

from controller import (
    Target,
    create_plan,
    canonical_digest,
    authorization_phrase,
    validate_authorization,
)

from linux_device import (
    KernelIdentity,
    inspect_path,
    rediscover_target,
    validate_kernel_identity,
)


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def bind_kernel(plan, identity):
    unsigned = dict(plan)

    previous = unsigned.pop("plan_sha256")

    require(
        canonical_digest(unsigned) == previous,
        "Original plan digest mismatch",
    )

    require(
        "kernel_identity" not in unsigned,
        "Plan already kernel-bound",
    )

    target = Target(**unsigned["target"])

    validate_kernel_identity(
        identity, identity, target
    )

    unsigned["kernel_identity"] = asdict(identity)

    unsigned["plan_sha256"] = canonical_digest(
        unsigned
    )

    return unsigned


def create_bound_plan(bundle, device):
    target = rediscover_target(device)

    first = inspect_path(device)

    plan = create_plan(bundle, target)

    final = rediscover_target(device)

    require(
        target.identity() == final.identity(),
        "Device changed during planning",
    )

    second = inspect_path(device)

    validate_kernel_identity(
        first, second, final
    )

    return bind_kernel(plan, second)


def validate_bound_plan(
    plan, phrase, observed, kernel
):
    validate_authorization(
        plan, phrase, observed
    )

    expected = KernelIdentity(
        **plan["kernel_identity"]
    )

    validate_kernel_identity(
        expected, kernel, observed
    )

    return expected
