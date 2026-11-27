# ADR 0004: Safe File Transactions, Protected Paths, and Self-Update Boundary

- **Status:** Accepted
- **Date:** 2026-11-27

## Context

Interrupting a direct write to an `.nro` on SD (`sdmc:/`) can leave a truncated or corrupted binary, and overwriting `kaiHEN`, `hbmenu.nro`, or the running `KaiUpdater.nro` can break homebrew boot or crash mid-execution.

## Decision

1. **Staging & Transaction Journal (`v0.1.0` single-NRO):**
   - Download into `sdmc:/config/kaiupdater/tmp/<id>.part`.
   - Validate downloaded byte length, SHA-256 (`asset.digest` and/or `sha256_asset` manifest), and valid `NRO0`/`ASET` structure (plus warn/flag if `OUN0` is missing/Switch1).
   - Write `sdmc:/config/kaiupdater/journal.json` before mutating `target`.
   - Move existing `target` to `<target>.bak` (or backup in `tmp/`), rename staged file to `target`, update `journal.json` to `committed`, remove backup, update `state.json`, and clear `journal.json`.
   - On failure or startup recovery, inspect `journal.json` and restore `<target>.bak` if `target` is missing or incomplete.
2. **Protected Paths:**
   - Hard-deny any destination resolving outside `sdmc:/` or matching `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/hbmenu.nro`, system partitions, or the running `KaiUpdater.nro` path.
3. **Self-Update Policy:**
   - Self-update is **disabled** in `v0.1.0` and `v0.2.0` (`Protected Path` rejection when targeting `KaiUpdater.nro`). It will be enabled only in `v1.0.0` after running-binary replacement behavior under `ounce-hbloader` is verified on physical Switch 2 hardware.

## Consequences

- We do **not** claim hardware power-loss atomicity on FAT32/exFAT (`sdmc:`); instead we provide deterministic staging, pre-commit validation, and journaled rollback recovery for interrupted operations.
