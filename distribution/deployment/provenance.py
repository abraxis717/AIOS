"""Release metadata and source provenance validation."""

import json
import re

from pathlib import Path

from bundle import regular_file, sha256_file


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
