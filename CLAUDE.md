# AIOS DEV — repository coding instructions

Read `README.md`, `docs/architecture.md`, and `docs/claude-handoff.md` before changing the substrate. Use branch-based development with pull requests; no autonomous merge or production promotion.

This repository's initial C11 implementation is a *new portable foundation*, NOT a verified port of the historical R1E1A/B/C artifacts. First validate exact source provenance and behavior before importing anything from the Mac evidence workspace. Never invent PASS, hardware tests, source hashes or trained weights.

Hard constraints: no platform-specific includes in `include/aios` or `src/core`; native sampling and acceleration belong in optional platform adapters. Do not equate logical drones, CPU/GPU lanes and compatible batch rows. Drone = full independent Elpis session; CGC = one component of that session. Shared trained weights, private mutable cognitive state, C/RS ticket lifecycle, FMS entitlement, Elpis-owned dependency scheduling and exact batching. No per-byte OS telemetry, model-weight clones, autonomous disk writeback, swap modifications, reboot or system-wide package installations.

The first implementation target is actual Arch Linux + macOS qualification of the portable API, including stress, sanitizer and source/provenance checks. Next: atomic FMS-to-admission semantics, reusable lanes, concurrency/expiry/retirement/rollback, normalized platform telemetry, and exact integration with `Elpis_DEV` `SwarmRuntime` (direct and mixed). Report bounded SEND BACK terminal receipts with SHA256, per-arm outcome, exact operation counts, quality, state/ownership conservation, blockers, and `PRODUCTION_QUALIFIED=false` unless explicitly established.
