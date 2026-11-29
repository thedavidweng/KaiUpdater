# Physical-Console Acceptance Checklist (Device Gates G1 & G2)

Run on physical Nintendo Switch 2 hardware running `kaiHEN`.
A clean host test run, sanitizer run, `nro-inspect` pass, Python catalog check, or Docker cross-build does **not** establish hardware compatibility.
Issue #12 (C12, consolidating #7) tracks these gates. C1-C10 and the C12 client behavior are implemented and covered off-console. Every gate below still requires a physical Switch 2 run before it can pass. C11 Managed-Resource ZIP (`#9`) is deferred Post-v1 and is not a v1 install path.

## Execution Rules

1. **Read-only coverage (G1):** Verify UI, local discovery, the embedded catalog, `nifm`/DNS/HTTPS TLS verification against the catalog origin and `api.github.com`, ETag caching, read-only kaiHEN inspection, and `hbmenu` exit when the console setup permits. Record any outstanding checks. G1 completion is optional for the v1.0.0 release and for starting G2.
2. **Tester-approved writes (G2, required for v1.0.0):** Verify single-NRO update, Contract 1 Single-NRO ZIP, Add App, checksum validation, batch update, cancel/rollback, external modification invalidation, source confirmation, and `Protected Path` safety on non-critical test `.nro` targets.
3. **Allowed status values:** `pass`, `fail`, `blocked`, `not tested`. Do not mark a row `pass` from host or container evidence.

Before G2, make an off-card backup of the disposable test NROs and KaiUpdater's
configuration and state. Record baseline hashes for the test targets and
protected files checked. Use the disposable targets for interruption and
recovery checks, and keep the backups until recovery and persistence are verified.

---

## Hardware & Artifact Provenance

| Field | Value |
|---|---|
| **Hardware-tested commit** | `bc043904ffba54ad800217d5424c19ab38af0aa5` (partial G1) |
| **Hardware-tested `KaiUpdater.nro` SHA-256** | `b8620216181a28423c9cd0efd09839620fca0cf4859dd0c352a116d2526f331e` |
| **Firmware / `kaiHEN` version** | `not tested` |
| **`[ounce]` SDK pins** | `libounce 20261127-1`, `libkaihen 20261127.1-1` |

### CI candidate and SD preflight

- [CI run 46225704524](https://github.com/thedavidweng/KaiUpdater/actions/runs/46225704524) built merge commit `bc043904ffba54ad800217d5424c19ab38af0aa5` for PR #22 at head `63695d4bc00ab9104357b9e1cf62521e512e7917`. The `0.1.0` NRO is 4,518,703 bytes. Its SHA-256 is `b8620216181a28423c9cd0efd09839620fca0cf4859dd0c352a116d2526f331e`. The SHA-256 matches `BUILDINFO.json`, `SHA256SUMS`, and the NRO inside the CI SD archive.
- The initial read-only FTP inspection found no `switch/KaiUpdater` directory. The existing `kaihen/nro-cleanup.txt` reported a clean exit for `sdmc:/hbmenu.nro`.
- The tester authorized the initial copy for G1. The CI NRO was placed at `sdmc:/switch/KaiUpdater/KaiUpdater.nro` and read back over FTP with a matching SHA-256. The tester's console screenshots show KaiUpdater v0.1.0 launched and browsing its inventory. The NRO hash still matched on readback after the screenshots.
- All three core SD hashes match both catalog tags `20261127` and `20261127.1`. This is an ambiguous SD fingerprint. The running kaiHEN version and system firmware still need on-console evidence. The inspected SD card has no `kaihen/system.json`, so G1.13 needs a console setup with an official `20261128.1+` manifest to exercise the verification path.
- After manual FTP maintenance, the SD held 16 eligible NROs. All have readable NACP. Four have persisted catalog bindings, one has an unconfirmed catalog candidate, and 11 have no source match in either the embedded or published snapshot. The temporary archives and the removed copy's stale binding were cleaned up. G2 still requires the updater's own installer on console.
- The follow-up catalog adds verified stable, standalone Switch 2 NROs for KaiDump, Chromium NX, and NX2 BreRun. All three match the observed SD hashes. The registered wiliwili-plus source awaits a stable release with `wiliwili-plus.nro`.

---

## Gate G1: Read-Only Inventory, UI, Network & TLS

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | `KaiUpdater` appears once in `hbmenu` (`sdmc:/switch/KaiUpdater/KaiUpdater.nro`) with icon, author, and version. | `not tested` | |
| 2 | Launches cleanly under `ounce-hbloader` with zero `nro-cleanup.txt` errors. | `not tested` | The app launched on console. The available cleanup report names `hbmenu.nro`. A KaiUpdater cleanup result is pending. |
| 3 | Discovers `sdmc:/switch/` NROs without a hand-written `repos.json`, shows NACP versions, and migrates a legacy `repos.json` losslessly when one is present. | `not tested` | Clean-config discovery showed 19 entries with valid NACP, matching the 20 on-card NROs minus KaiUpdater. The initial candidate mislabeled 13 entries with no source as `Version order unknown` and made distinct paths with the same app name hard to tell apart. The fixes and legacy migration need a console retest under #12. |
| 4 | HTTPS requests to the catalog origin and `api.github.com` succeed with `CURLOPT_SSL_VERIFYPEER=1` and `CURLOPT_SSL_VERIFYHOST=2`. | `not tested` | Critical TLS assumption check |
| 5 | Catalog and GitHub `ETag` / `If-None-Match` re-checks return 304, keep the cached document, and honor primary/secondary rate limits and `Retry-After` cooldowns. Final-response `Date` drives the 72-hour freshness window. | `not tested` | Do not assume 304 requests are exempt under all GitHub anonymous or secondary limits |
| 6 | UI remains responsive (non-blocking) during network checks. D-Pad, Stick, Touch, A/B/X/Y/L/R/Minus/+ work, including filter tabs All / Updates / Up to date / Unidentified. | `not tested` | |
| 7 | Dock/undock resolution changes and sleep/wake resume recover display and network cleanly. | `not tested` | |
| 8 | Clean exit (`+`) returns to `hbmenu`; the read-only gate changes only expected KaiUpdater cache metadata. | `not tested` | |
| 9 | Render native UI and CJK text with the shared fonts; exercise Minus, filter tabs, and `swkbd` without installing. | `not tested` | |
| 10 | Discover local NROs and browse the embedded catalog while offline, including an already cached `catalog_v1.json` when present. | `not tested` | |
| 11 | Refresh `https://thedavidweng.github.io/KaiUpdater/v1/catalog.json` over HTTPS, record final-response `Date` and conditional caching, and fetch one custom repository from the GitHub API. | `not tested` | |
| 12 | Inspect source confirmation, ambiguous forks, and the on-demand Release Notes modal. | `not tested` | |
| 13 | Lazily load read-only `libkaihen` `HenStatus` (16-byte, forward-compatible `HEN_PROTOCOL_VERSION`), published IPC plugin names, core SD release fingerprint verdict (`Missing` / `Mixed` / `Unknown` / `Matched` / `Ambiguous`, with `hbmenu.nro` reported independently without narrowing ambiguous core matches), and official `20261128.1+` `system.json` (`components[]` + `files[]`) verification on `AsyncWorker` via `Minus` -> `kaiHEN System Diagnostics (Read-Only)` (and `X` re-verify). Do not write `sdmc:/kaihen/`. | `not tested` | |

---

## Gate G2: Tester-Approved File Transactions (v1)

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | Single `.nro` download streams to `tmp/`, verifies SHA-256 + `NRO0`/`MOD0`/`OUN0 (platform=2)`/`ASET`, checks SD space, and commits via write-ahead journal and backup preservation (crash recovery, not hardware power-loss atomicity). | `not tested` | |
| 2 | Canceling mid-download (`B`) leaves the existing `.nro` untouched and cleans temporary files. | `not tested` | |
| 3 | Batch update (`Y`) updates only confirmed, verified, fresh catalog or release entries and skips up to date, stale, rate-limited, asset-changed, locally newer, unknown version, ambiguous, missing checksum, unauthorized, unconfirmed, and unverified assets. | `not tested` | |
| 4 | Modifying or replacing a bound `.nro` externally (`X` refresh forces full SHA-256 re-verification even if size/mtime collide) invalidates `state.json`, re-reads `NACP`, and sets `reconfirmation_required` unless the new hash matches a verified artifact of the bound repository. | `not tested` | |
| 5 | Interrupted transaction recovery (`journal.json`, including `.prev` / `.tmp`) restores backup idempotently on next launch, preserves corrupt journals and conflicting targets, and blocks new writes while unresolved. | `not tested` | Host subprocess tests cover process crash only. |
| 6 | Protected paths (`kaihen/`, `hbmenu.nro`, `KaiUpdater.nro`) and destinations outside `sdmc:/switch/*.nro` are rejected without modification. | `not tested` | |
| 7 | Update a disposable app from a validated Single-NRO ZIP (Contract 1) and install another through Add App. | `not tested` | |
| 8 | Explicitly use Reinstall Latest for a different build with the same NACP version. | `not tested` | |
| 9 | Reject bad checksums and wrong-platform NROs without modifying the target. | `not tested` | |
| 10 | Flag competing forks (including identical NACP title/author after external `.nro` replacement) as `reconfirmation_required`, show `Current binding` alongside competing candidates with `Cancel` focused by default, require explicit `Replace App` confirmation before overwriting, and exclude conflicted, unconfirmed, or stale packages from batch updates. | `not tested` | |
| 11 | Verify `bindings.json` and `state.json` (`schema_version = 2`, keyed by `canonical_target_rel`) persist across restarts and preserve user data. | `not tested` | |

## Post-v1 Gate: Managed-Resource ZIP (C11, #9)

Not implemented. These checks cannot pass until Contract 2 exists, and they stay `not tested` until then and until a physical console run.

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | Install only reviewed resource mappings, preserve excluded user data and config, and reject protected paths and ownership conflicts. | `not tested` | Deferred Post-v1. No installer path in the current build. |
| 2 | Verify ownership manifests, obsolete-file cleanup, cancellation, interrupted recovery, and persistence across restarts on disposable packages. | `not tested` | Deferred Post-v1. No installer path in the current build. |

## Post-v1 Self-Update Loader Probe (#11)

The probe uses the normal `TransactionInstaller` and the Switch 2 Framebuffer. It uses a local fixture as the download transport. The target and recovery metadata are under `sdmc:/switch/KaiUpdaterProbe/`. The normal updater and system files are outside the fixture.

Run `make self-update-probe` inside the pinned Switch 2 build container. Copy the contents of `dist/self-update-probe/` to the SD card root. Before each case, start with a fresh copy of the fixture and record the SHA-256 of `switch/KaiUpdaterProbe/switch/Probe.nro` and `switch/KaiUpdaterProbe/replacement.bin`. Keep a copy of the original probe off the card until the cases finish.

| Case | Console action and expected evidence | Status |
|---|---|---|
| Reject an invalid digest | Change the digest for `replacement.bin` in the fixture's `SHA256SUMS` to a different 64-digit value. In hbmenu open `KaiUpdaterProbe` → `switch` → `Probe.nro`, then press **A**. Verify SHA-256 rejection and read back the original target hash. | `not tested` |
| Commit while running | Open the original probe and press **A**. Verify that the original code still responds after the transaction reports the replacement SHA-256. Exit with **+** and confirm return to hbmenu. Relaunch the same path and verify the replacement code's screen and the target hash. | `not tested` |
| Recover a missing target | Open the original probe and press **X** to stop the real transaction at its simulated interruption after backup. Exit with **+**, then open `KaiUpdaterProbeRecovery.nro` from `sdmc:/switch/` and press **A**. Confirm the original hash was restored and the original code launches. Reopen the recovery launcher and verify that it reports no pending transaction. | `not tested` |

Record the Switch 2 firmware, kaiHEN and ounce-hbloader revisions, SD filesystem, probe commit and hashes, and the loader's cleanup result for each case. The independent launcher exercises recovery when the probe's original path is absent. The fault injection stops the transaction at a controlled point. Power-loss durability and a production self-update path require separate evidence.
