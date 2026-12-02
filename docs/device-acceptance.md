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
| **Latest hardware-tested commit** | `a81709ae91315f2b08cf38c4a1260f3a2cce7b7d` (G2.7 ZIP update) |
| **Latest hardware-tested `KaiUpdater.nro` SHA-256** | `9127ae260280335b96a25614ea967f342fbb3f2c80098cf5286fbcc1ba736b40` |
| **Firmware / `kaiHEN` version** | Switch 2 firmware `23.0.1` (confirmed on console; `libounce` `hosversionGet()` compatibility fallback `20.0.0` is omitted) / `kaiHEN` live runtime version `not tested` |
| **`[ounce]` SDK pins** | `libounce 20261127-1`, `libkaihen 20261127.1-1` |

### CI candidate and SD preflight

- [CI run 46225704524](https://github.com/thedavidweng/KaiUpdater/actions/runs/46225704524) built merge commit `bc043904ffba54ad800217d5424c19ab38af0aa5` for PR #22 at head `63695d4bc00ab9104357b9e1cf62521e512e7917`. The `0.1.0` NRO is 4,518,703 bytes. Its SHA-256 is `b8620216181a28423c9cd0efd09839620fca0cf4859dd0c352a116d2526f331e`. The SHA-256 matches `BUILDINFO.json`, `SHA256SUMS`, and the NRO inside the CI SD archive.
- The initial read-only FTP inspection found no `switch/KaiUpdater` directory. The existing `kaihen/nro-cleanup.txt` reported a clean exit for `sdmc:/hbmenu.nro`.
- The tester authorized the initial copy for G1. The CI NRO was placed at `sdmc:/switch/KaiUpdater/KaiUpdater.nro` and read back over FTP with a matching SHA-256. The tester's console screenshots show KaiUpdater v0.1.0 launched and browsing its inventory. The NRO hash still matched on readback after the screenshots.
- All three core SD hashes match both catalog tags `20261127` and `20261127.1`. The two upstream releases shipped identical core files. KaiUpdater removed release inference from file hashes after this finding. The running kaiHEN version and system firmware still need on-console evidence. The inspected SD card has no `kaihen/system.json`, so G1.13 needs a console setup with an official `20261128.1+` manifest to exercise the verification path.
- After manual FTP maintenance, the SD held 16 eligible NROs. All have readable NACP. Four have persisted catalog bindings, one has an unconfirmed catalog candidate, and 11 have no source match in either the embedded or published snapshot. The temporary archives and the removed copy's stale binding were cleaned up. G2 still requires the updater's own installer on console.
- The follow-up catalog adds verified stable, standalone Switch 2 NROs for KaiDump, Chromium NX, and NX2 BreRun. All three match the observed SD hashes. A subsequent catalog update verified and added the official wiliwili-plus v1.6.3 NRO under its current name.
- The follow-up [CI run 46233504097](https://github.com/thedavidweng/KaiUpdater/actions/runs/46233504097) passed both host jobs and the Switch 2 artifact audit. It built merge commit `2c67a710456fac67013fe508f0972e07d77cfde0` for PR #22 head `0cc2fcdeacb4d37163302487c17a93c768ff3f5d`. The candidate NRO is 4,522,799 bytes and has SHA-256 `3888de114c2876d2f470d4d73d347aa7b4fa6e2e9e67d611882fd55865690b03`. The candidate hash was checked against the CI archive and manifest. Console verdicts are recorded below.
- The tester authorized G2 after CI. The candidate and disposable KaiDump 1.0.5, Akira 1.0.4, and blacklist-tool 1.0.0 binaries were transferred to the SD card and their hashes verified on readback. The test copies are under `switch/KaiUpdater-G2/`. The original fixture downloads and the pre-test bindings are held temporarily off-card for this session.
- The tester confirmed the catalog sources and tried updating the KaiDump and Akira fixtures on CI commit `2c67a710456fac67013fe508f0972e07d77cfde0`. Both displayed `Stale metadata`, then failed with `SSL peer certificate or SSH remote key was not OK`. FTP readback matched both pre-test NRO hashes. The console clock had dated new SD writes 2026-01-02, before the observed GitHub certificates became valid.
- The tester corrected the console clock and retried on the same CI NRO. KaiDump updated to 1.1.1. FTP readback and the schema-v2 install record both matched SHA-256 `262a9d38cf2ac8ffc7e4ac79058685c9875fc46223d3a87e31ca4fba832036b0`. Akira reached ZIP parsing and failed with `Invalid ZIP archive: Internal error`. Its original 1.0.4 SHA-256 was unchanged. The official 1.0.5 ZIP and extracted member matched the catalog hashes with the host extractor. The SD staging directory was empty after the tests.
- The same Akira error recurred on [CI run 46236979462](https://github.com/thedavidweng/KaiUpdater/actions/runs/46236979462), merge commit `113d0a3a33c339d1b5c15ec8e971d60d8137a238`, NRO SHA-256 `bdeae27c48800cf18b89e3919dcc269cc68a80242dde821b0d2f2dac87b7a2db`. FTP confirmed the original Akira hash and empty staging again. [Diagnostic CI run 46244207023](https://github.com/thedavidweng/KaiUpdater/actions/runs/46244207023) reproduced the failure and recorded `ZIP archive open: Internal error [libzip 1.12.1, code 20, detail 0]` with the expected download hash. libzip needed secure entropy to open the archive, and Horizon lacks `/dev/urandom`.
- [CI run 46253637514](https://github.com/thedavidweng/KaiUpdater/actions/runs/46253637514) built the libounce `randomGet` repair from merge commit `a81709ae91315f2b08cf38c4a1260f3a2cce7b7d`. On 2026-11-29 the tester reported a successful console update of the disposable Akira 1.0.4 copy to 1.0.5. FTP readback of both the KaiUpdater NRO and `switch/KaiUpdater-G2/akira.nro` matched their expected hashes. The schema-v2 install record reports NACP `1.0.5`, tag `v1.0.5`, asset `akira-ounce-1.0.5.zip`, and installed SHA-256 `3f7f27ffc6e86bda0fb11e8579710f1bbf016e8198681904d832794778a7625c`, matching the catalog member. Staging was empty and no transaction journal or sidecars remained. The retained error log predates the successful install.

---

## Gate G1: Read-Only Inventory, UI, Network & TLS

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1 | `KaiUpdater` appears once in `hbmenu` (`sdmc:/switch/kaiupdater/kaiupdater.nro`) with icon, author, and version. | `not tested` | |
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
| 13 | Lazily load read-only `libkaihen` `HenStatus` (16-byte, forward-compatible `HEN_PROTOCOL_VERSION`), published IPC plugin names, and official `20261128.1+` `system.json` (`components[]` + `files[]`) verification on `AsyncWorker` via `Minus` -> `kaiHEN System Diagnostics (Read-Only)` (and `X` re-verify). Do not write `sdmc:/kaihen/`. | `not tested` | |

---

## Gate G2: Tester-Approved File Transactions (v1)

| # | Acceptance Criterion | Status | Notes |
|---:|---|---|---|
| 1a | Single `.nro` download, SHA-256 verification, and install commit on a disposable target. | `pass` | KaiDump 1.0.5 → 1.1.1 after clock correction. Final NRO and schema-v2 state record hashes matched, and `tmp/` was clean afterward. |
| 1b | Direct on-console observation of mid-flight `tmp/` staging, `NRO0`/`MOD0`/`OUN0 (platform=2)`/`ASET` rejection, SD free-space rejection, write-ahead journal files, and backup preservation (crash recovery, not hardware power-loss atomicity). | `not tested` | Covered off-console by host fault-injection tests; console interruption and invalid-binary checks remain tracked in G2.5 and G2.9. |
| 2 | Canceling mid-download (`B`) leaves the existing `.nro` untouched and cleans temporary files. | `not tested` | |
| 3 | Batch update (`Y`) updates only confirmed, verified, fresh catalog or release entries and skips up to date, stale, rate-limited, asset-changed, locally newer, unknown version, ambiguous, missing checksum, unauthorized, unconfirmed, and unverified assets. | `not tested` | |
| 4 | Modifying or replacing a bound `.nro` externally (`X` refresh forces full SHA-256 re-verification even if size/mtime collide) invalidates `state.json`, re-reads `NACP`, and sets `reconfirmation_required` unless the new hash matches a verified artifact of the bound repository. | `not tested` | |
| 5 | Interrupted transaction recovery (`journal.json`, including `.prev` / `.tmp`) restores backup idempotently on next launch, preserves corrupt journals and conflicting targets, and blocks new writes while unresolved. | `not tested` | Host subprocess tests cover process crash only. |
| 6 | Protected paths (`kaihen/`, `hbmenu.nro`, `kaiupdater.nro` in any case) and destinations outside `sdmc:/switch/*.nro` are rejected without modification. | `not tested` | |
| 7a | Update a disposable app from a validated Single-NRO ZIP (Contract 1). | `pass` | Akira 1.0.4 → 1.0.5 on the libounce entropy repair. The installed NRO and state record matched the catalog member hash. |
| 7b | Install another disposable app through Add App. | `not tested` | |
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
