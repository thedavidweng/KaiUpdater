# Physical-Console Acceptance Checklist (Device Gates G1 & G2)

Run on physical Nintendo Switch 2 hardware running `kaiHEN`.
A clean host test run or Docker cross-build does **not** establish hardware compatibility.
Issue #12 (C12, consolidating #7) tracks the v1 gates. C1-C12 features listed below are planned and must be implemented before their checks can pass.

## Execution Rules

1. **Read-only first (Gate G1):** Verify UI, `NACP` inventory scan, `nifm`/DNS/HTTPS TLS verification against `api.github.com`, ETag caching, and `hbmenu` exit **before** authorizing any SD writes.
2. **Tester-approved writes (Gate G2):** Verify single-NRO update, checksum validation, batch update, cancel/rollback, external modification invalidation, and `Protected Path` safety on non-critical test `.nro` targets.
3. **Allowed status values:** `pass`, `fail`, `blocked`, `not tested`.

---

## Hardware & Artifact Provenance

| Field | Value |
|---|---|
| **Hardware-tested commit** | `not tested` |
| **Hardware-tested `KaiUpdater.nro` SHA-256** | `not tested` |
| **Firmware / `kaiHEN` version** | `not tested` |
| **`[ounce]` SDK pins** | `libounce 20261127-1`, `libkaihen 20261127.1-1` |

---

## Gate G1: Read-Only Inventory, UI, Network & TLS

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | `KaiUpdater` appears once in `hbmenu` (`sdmc:/switch/KaiUpdater/KaiUpdater.nro`) with icon, author, and version. | `not tested` | |
| 2 | Launches cleanly under `ounce-hbloader` with zero `nro-cleanup.txt` errors. | `not tested` | |
| 3 | Reads `sdmc:/config/kaiupdater/repos.json` and displays local `NACP` versions accurately. | `not tested` | |
| 4 | HTTPS requests to `api.github.com` succeed with `CURLOPT_SSL_VERIFYPEER=1` and `CURLOPT_SSL_VERIFYHOST=2`. | `not tested` | Critical TLS assumption check |
| 5 | `ETag` / `If-None-Match` conditional re-checks return 304 and preserve cached metadata while honoring primary/secondary rate limits and `Retry-After` cooldowns. | `not tested` | Do not assume 304 requests are exempt under all GitHub anonymous or secondary limits |
| 6 | UI remains responsive (non-blocking) during network checks; D-Pad, Stick, Touch, A/B/X/Y/L/R/+ work. | `not tested` | |
| 7 | Dock/undock resolution changes and sleep/wake resume recover display and network cleanly. | `not tested` | |
| 8 | Clean exit (`+`) returns to `hbmenu`; only expected KaiUpdater cache metadata changes during the read-only gate. | `not tested` | |
| 9 | Render native UI and CJK text with the shared fonts; exercise Minus, filter tabs, and `swkbd`. | `not tested` | |
| 10 | Discover local NROs and use the embedded catalog while offline. | `not tested` | |
| 11 | Refresh the catalog over HTTPS from GitHub Pages, check final response Date and conditional caching, and fetch a custom repository from the GitHub API. | `not tested` | |
| 12 | Inspect source confirmation, ambiguous forks, and the on-demand Release Notes modal. | `not tested` | |
| 13 | Show read-only `libkaihen` status and verify `system.json` shared library information. | `not tested` | |

---

## Gate G2: Tester-Approved File Transactions (v1)

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | Single `.nro` download streams to `tmp/`, verifies SHA-256 + `NRO0`/`MOD0`/`OUN0 (platform=2)`/`ASET`, checks SD space, and commits via write-ahead journal and backup preservation (crash recovery, not hardware power-loss atomicity). | `not tested` | |
| 2 | Canceling mid-download (`B`) leaves existing `.nro` untouched and cleans temporary files. | `not tested` | |
| 3 | Batch update (`Y`) updates only verified `UpdateAvailable` entries whose release metadata is `Fresh` or `ValidatedNotModified`, and skips `UpToDate`, `StaleCache`, `StaleOnRateLimit`, `AssetChanged`, `LocalNewer`, `UnknownVersion`, `AmbiguousAsset`, `MissingChecksumManifest`, `UnauthorizedTarget`, and unverified assets. | `not tested` | |
| 4 | Modifying an installed `.nro` externally invalidates `state.json` on next scan and re-reads `NACP`. | `not tested` | |
| 5 | Interrupted transaction recovery (`journal.json`, including `.prev` / `.tmp`) restores backup idempotently on next launch, preserves corrupt journals and conflicting targets, and blocks new writes while unresolved. | `not tested` | Host subprocess tests cover process crash only. |
| 6 | Protected paths (`kaihen/`, `hbmenu.nro`, `KaiUpdater.nro`) and destinations outside `sdmc:/switch/*.nro` are rejected without modification. | `not tested` | |
| 7 | Update a disposable app from a validated Single-NRO ZIP and install another through Add App. | `not tested` | |
| 8 | Explicitly use Reinstall Latest for a different build with the same NACP version. | `not tested` | |
| 9 | Reject bad checksums and wrong-platform NROs without modifying the target. | `not tested` | |
| 10 | Reject fork mismatches until the correct source is confirmed and exclude unconfirmed or stale packages from batch updates. | `not tested` | |
| 11 | Verify bindings and installation state persist across restarts and preserve user data. | `not tested` | |

## Post-v1 Gate: Managed-Resource ZIP (C11, #9)

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | Install only reviewed resource mappings, preserve excluded user data and config, and reject protected paths and ownership conflicts. | `not tested` | |
| 2 | Verify ownership manifests, obsolete-file cleanup, cancellation, interrupted recovery, and persistence across restarts on disposable packages. | `not tested` | |
