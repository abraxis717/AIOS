"""Release metadata and source provenance validation."""

import json
import re

from pathlib import Path

from bundle import regular_file, sha256_file
from target_plan import compare, load_plan


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def verify_provenance(directory, expected_commit):
    directory = Path(directory)

    metadata = regular_file(
        directory / "build.json"
    )

    require(
        metadata.stat().st_size <= 4 * 1024**2,
        "Release metadata exceeds size limit",
    )

    checksums = regular_file(
        directory / "SHA256SUMS"
    )

    matches = []

    for line in checksums.read_text().splitlines():
        fields = line.split(maxsplit=1)

        if (
            len(fields) == 2
            and fields[1].lstrip("*") == "build.json"
        ):
            matches.append(fields[0])

    require(
        len(matches) == 1,
        "Missing or ambiguous metadata checksum",
    )

    require(
        re.fullmatch(r"[0-9a-f]{64}", matches[0]),
        "Invalid metadata checksum",
    )

    require(
        sha256_file(metadata) == matches[0],
        "Release metadata checksum mismatch",
    )

    data = json.loads(metadata.read_text())

    require(
        isinstance(data, dict),
        "Invalid release metadata",
    )

    require(
        data.get("profile") == "desktop",
        "Unsupported release profile",
    )

    source = data.get("source")

    require(
        isinstance(source, dict),
        "Missing source provenance",
    )

    require(
        source.get("state") == "committed",
        "Release source is not committed",
    )

    require(
        re.fullmatch(
            r"[0-9a-f]{40}",
            str(source.get("commit", "")),
        ),
        "Invalid source commit",
    )

    require(
        source["commit"] == expected_commit,
        "ISO source commit differs from requested commit",
    )

    require(
        re.fullmatch(
            r"[0-9a-f]{40}",
            str(source.get("tree", "")),
        ),
        "Invalid source tree identity",
    )

    require(
        re.fullmatch(
            r"[0-9a-f]{64}",
            str(source.get("archive_sha256", "")),
        ),
        "Invalid source archive digest",
    )

    return source


def verify_target(directory, plan_file=None):
    """What a bundle may say about a machine, or None: nothing.

    The image is only read. Without a plan it is what the image says it was built for.
    With one, the image has to be built with that plan, and to prove that it has all that it
    asks for. Whether the packages of any other image would do is what target_plan.py compare says.
    """
    built = json.loads(
        (Path(directory) / "build.json").read_text()
    ).get("target")

    if plan_file is None and built is None:
        return None

    if plan_file is None:
        require(
            isinstance(built, dict),
            "Invalid target provenance",
        )
        plan = dict(built, digest=built.get("plan_digest"))
    else:
        plan = load_plan(plan_file)

        if plan["mode"] == "portable":
            require(
                built is None,
                "The image was built for a target, "
                "and the plan is the portable one",
            )
            return None

        status, reasons = compare(plan, directory)

        require(
            status != "incompatible",
            "The image lacks what the target needs; "
            "build one with this plan: " + ", ".join(reasons),
        )
        require(
            status == "compatible",
            "The image does not prove that it has what the target needs; "
            "build one with this plan: " + ", ".join(reasons),
        )
        # At the start the system is compared with the plan that is in the image. A claim for
        # another one would never be looked at, and could seem to be confirmed by the wrong plan.
        inside = built.get("plan_digest") if isinstance(built, dict) else None
        require(
            inside == plan["digest"],
            "The image has the packages of this plan, but it was built "
            + (f"for plan {inside}" if inside else "for no particular machine")
            + f", and that is what it is held against at the start. "
            f"The plan asked for is {plan['digest']}. Build an image with it: "
            "make live-image PLAN=FILE; or make the bundle without "
            "--target-plan, which then claims nothing more than the image does",
        )

    return {
        "schema": plan["schema"],
        "version": plan["version"],
        "plan_digest": plan["digest"],
        "policy_sha256": plan["policy_sha256"],
        "image": "built-for-plan",
        "packages": sorted(plan["packages"] + plan["own_packages"]),
        "modules": plan["modules"],
        "unknown": plan["unknown"],
        "complete": not plan["unknown"],
    }
