# KaiUpdater: Compatibility, Behavior & Technical Notes

This document holds the verification status, architecture, update safety guarantees, platform notes, build artifact details, and risk disclosures referenced from [`README.md`](../README.md). Field-by-field configuration lives in [`docs/configuration.md`](configuration.md).

## Verification Status Summary

| Layer | Status | Scope / Evidence |
|---|---|---|
| **Portable Core & UI State (`make host-test`, `make host-test-sanitizers`, catalog Python checks, `tests/verify_sha256.py`)** | **Verified on host (Linux & macOS)** | C++20 suites covering foundation, repository state, GitHub client, catalog client, discovery and bindings, installer, ZIP extraction, kaiHEN diagnostics, updater shell, lifecycle, and smoke; ASan/UBSan/TSan; Python catalog schema, discovery, and refresh checks; Python `hashlib`/OpenSSL SHA-256 parity |
| **NRO inspection (`make nro-inspect`)** | **Verified on host** | Shared C++ parser CLI used by the catalog generator. Host inspection is not console execution. |
| **Switch 2 Cross-Build (`make docker-build`)** | **Verified in container** | Pinned `devkita64:20260219` + `libounce 20261127-1`; `audit-artifacts.sh` verified `OUN0 (platform=2, ver=1)`, `NACP`, embedded catalog bytes, `.debug_info`/`.symtab`, zero Switch 1/`OunceVK` linkage, and TLS policy |
| **Horizon-styled UI screenshots** | **Rendered on host** | README screenshots come from the real `FramebufferRenderer` and `UpdaterController` compiled on macOS with sample data and the bundled Noto Sans font; on-console appearance with `pl:u` shared fonts is part of `Gate G1` |
| **Physical Switch 2 Hardware (`Gate G1 / G2` / Post-v1)** | **Partial G1 and G2 evidence** | The CI candidate launched and showed 19 installed NROs with their NACP metadata. Disposable KaiDump (direct NRO) and Akira (Single-NRO ZIP) updates passed with verified SD readback. See [`docs/device-acceptance.md`](device-acceptance.md) for build provenance and outstanding checks. |

## Architecture

C1-C10 and C12 are in the client. C11 (Contract 2 Managed-Resource ZIP, `#9`) and self-update (`#11`) are not. Publication rules remain in [catalog governance](catalog-governance.md).

```
+-------------------------------------------------------------------+
|  Switch 2 UI & Platform Layer (src/platform/)                     |
|  - libounce linear Framebuffer + switch-freetype + pl:u fonts     |
|  - Horizon System Settings layout (shared with KaiLocale)         |
|  - switch-libjpeg-turbo (embedded NRO icon decode)                |
|  - pad + touch + applet + swkbd (Add App, bind / switch source)   |
|  - switch-curl (Horizon ssl TLS verification) + socket + nifm     |
+---------------------------------+---------------------------------+
                                  | Narrow abstract interfaces
                                  v (include/kaiupdater/platform_services.hpp)
+-------------------------------------------------------------------+
|  Portable C++20 Core (src/core/, include/kaiupdater/)             |
|  - UpdaterController: filters, source menu, confirm, notes        |
|  - AsyncWorker: catalog refresh, discovery, HTTP/FS on a worker   |
|  - CatalogClient: embedded bin2s, SD cache, ETag, 72h Date        |
|  - Discovery: sdmc:/switch/ scan, bindings, 5-level identification|
|  - NroParser / nro-inspect: NRO0 / MOD0 / OUN0 / ASET / NACP      |
|  - VersionResolver: NACP ordering, SemVer, dotted, calendar       |
|  - GitHubClient: custom repos, Add App, on-demand Release Notes   |
|  - TransactionInstaller + switch-zlib Contract 1 Single-NRO ZIP   |
|  - kaiHEN diagnostics: HenStatus, SD fingerprint, system.json     |
+-------------------------------------------------------------------+
```

Key decisions are recorded in [`docs/adr/`](adr/):

- [`ADR 0001`](adr/0001-renderer-and-ui-stack.md): `libounce` linear `Framebuffer` + `switch-freetype` + `libjpeg-turbo`
- [`ADR 0002`](adr/0002-dependencies-networking-json-crypto.md): C++20, `switch-curl` (Horizon `ssl`), `yyjson`, portable SHA-256, `switch-zlib` ZIP reader
- [`ADR 0003`](adr/0003-version-inventory-and-state-model.md): catalog discovery, `canonical_target_rel`, NACP ordering, read-only kaiHEN diagnostics
- [`ADR 0004`](adr/0004-safe-transaction-and-self-update-policy.md): staging, transaction journal, Protected Paths, Contract 1, and the self-update boundary

## Implemented capabilities (C1-C10, C12)

1. **Static catalog, no setup file.** `CatalogClient` loads the embedded `catalog/v1/catalog.json` (`bin2s`), then `sdmc:/config/kaiupdater/catalog_v1.json` when that cache validates, then replaces the cache only after a full schema and URL check of an HTTPS body from `https://thedavidweng.github.io/KaiUpdater/v1/catalog.json`. Redirects clear accumulated headers so `ETag` and `Date` come from the final response. HTTP 200 and 304 both set the Server Clock. Automatic batch updates require catalog `generated_at` and each package `last_verified_at` to be at most 72 hours behind that clock. If the clock or either timestamp is missing, batch updates stay off. Refresh is due about every six hours. Repeated failures do not stretch the window.
2. **Five-level discovery.** The scan walks `sdmc:/switch/*.nro` and one directory deeper (`sdmc:/switch/<app>/*.nro`), and also keeps targets already present in bindings or custom repos. Hidden names, Protected Paths, and KaiUpdater's own NRO are skipped. Identification order is: persisted binding, unique exact NRO SHA-256, normalized NACP title and author (explicit confirmation required, and excluded from batch until confirmed), filename suggestion (never an automatic replace), then unidentified until Add App or a manual bind. Hash cache entries live in `local_hashes.json` and are recomputed before install.
3. **Bindings and migration.** `bindings.json`, `custom_repos.json`, and `state.json` v2 are keyed by `canonical_target_rel`. Legacy `repos.json` is copied forward without deleting the original. Legacy `state.json` v1 is rewritten in place under the same key, keeping release, asset, path, and hash fields. Switching a fork stores the new source and keeps the previous custom definition and the original catalog identity for Restore Upstream Source.
4. **Contract 1 Single-NRO ZIP.** A reviewed catalog ZIP is staged, hash-checked, and streamed with the already-linked `switch-zlib`. Exactly one declared `.nro` member is extracted; absolute paths, `..`, encryption, symlinks, collisions, and extra payload members are rejected. The extracted NRO then uses the same `TransactionInstaller` path as a raw `.nro`. Contract 2 is not implemented.
5. **Console source UX.** `Minus` opens Add App (`swkbd`), Bind / Switch Source, Restore Upstream Source, custom Stable/Prerelease channel toggle, interactive Select Release Asset picker, Unbind / Remove Custom Source, on-demand ETag-cached View Release Notes, and read-only kaiHEN System Diagnostics. `X` refreshes the catalog and checks custom sources. `L` / `R` switch All, Updates, Up to date, and Unidentified. `Y` batch-updates only confirmed, verified, fresh updates. `A` is the primary action, including Reinstall Latest when the NACP version matches but the bytes do not.
6. **Read-only kaiHEN.** `Switch2PlatformServices::query_kaihen_runtime()` queries `<kaihen.h>` (`kaihenGetRoSession`, `kaihenOpenHomebrewSession`, `henGetStatus`, `henGetPluginCount`, `henGetPluginName`) into a forward-compatible 16-byte `HenStatus` snapshot without closing the non-owned `ldr:ro` override or opening plugin/FS/SM mutation sessions. When the user opens `Minus` -> `kaiHEN System Diagnostics (Read-Only)` (or presses `X` inside the modal), `AsyncWorker` lazily runs `inspect_kaihen_sd_diagnostics`: it classifies the 3 core runtime files (`ro/main`, `hen/main`, `game/main`) into `Missing`, `Mixed`, `Unknown`, `Matched`, or `Ambiguous` without hashing `bootstrap.bin`, reports `hbmenu.nro` provenance independently without narrowing ambiguous core matches, and verifies official `kaiHEN 20261128.1+` `sdmc:/kaihen/system.json` (`version`, `components[]`, `files[]`) against `sdmc:/kaihen/lib/` with bounded parsing (`256 KiB`, `32` components, `128` files). Nothing in this path creates, replaces, or deletes `sdmc:/kaihen/`.

## Update Correctness & Safety Guarantees

1. **Local version detection & record invalidation**:
   - Inspects `NRO0` -> `ASET` -> `NACP` `display_version` (`0x3060`) and `MOD0`/`OUN0` platform metadata (`Switch2` vs `Switch1`/unknown).
   - Compares local NACP `display_version` with the CI-extracted remote NACP version for catalog packages. Tags are a best-effort hint for uncataloged custom repositories.
   - Cross-checks on-disk SHA-256 against `state.json` (and forces full SHA-256 re-verification on `X` refresh even when `size` and `mtime` match); if a bound file was replaced externally by bytes not attributable to a verified artifact of the bound repository, the stale `Installation Record` is invalidated, `NACP` is re-read, and `reconfirmation_required` / `identity_conflict` blocks batch updates until the user confirms the source (even when a competing fork shares identical NACP title and author).
2. **Explicit version & asset semantics**:
   - One comparator covers strict SemVer including prereleases, numeric dotted versions (`1.9 < 1.10`), and valid eight-digit calendar versions with numeric suffixes. A leading `v` and known platform tokens are stripped only for ordering. Incompatible families are not compared and are not downgraded.
   - Equal NACP versions with different SHA-256 are `Different build / replaced asset` and need an explicit Reinstall Latest.
   - Never silently picks among multiple matching assets (`AmbiguousAsset`), never ignores a missing configured `sha256_asset` (`MissingChecksumManifest`), and never silently downgrades (`LocalNewer`). Batch updates also require `Fresh` or `ValidatedNotModified` release metadata and a fresh catalog package; `StaleCache`, `StaleOnRateLimit`, unconfirmed sources, and source switches stay out of the unattended batch.
3. **Verified network & checksums**:
   - Enforces `CURLOPT_SSL_VERIFYPEER=1`, `CURLOPT_SSL_VERIFYHOST=2`, `CURLOPT_UNRESTRICTED_AUTH=0`, bounded request sizes, streaming downloads, cancellation, `ETag`/`If-None-Match`, and `Retry-After` / secondary rate-limit cooldowns.
   - Verifies SHA-256 against the catalog asset hash, the GitHub API `asset.digest` (`sha256:...`), and/or `sha256_asset` manifests (`SHA256SUMS`). A locally computed hash of a digest-less custom asset is labeled as a non-authenticated integrity check and is excluded from batch updates.
4. **Recoverable write-ahead file transactions**:
   - Checks SD free space -> downloads to `tmp/` -> verifies size, SHA-256, and Switch 2 `NRO0`/`MOD0`/`OUN0`/`ASET` (after Contract 1 extraction when the package is a ZIP) -> revalidates the target hash -> writes `Prepared` journal -> backs up the existing `.nro` -> writes `Promoting` journal -> swaps the staged file (`fsdev_rename`-safe `.prev` preservation) -> writes `Promoted` journal -> commits `state.json` -> writes `Committed` journal -> removes backup and journal. Cleanup failure keeps the `Committed` journal.
   - Startup recovery reconciles `journal.json` and `state.json` with their `.prev` and `.tmp` sidecars before deciding the store is clean. The commit point is the rename onto the primary name. Corrupt journals, unreadable `state.json`, and targets matching neither hash are preserved, and `recovery_required` blocks new writes and inventory invalidation. Process-crash recovery is distinct from hardware power-loss durability on FAT32/exFAT (`sdmc:`), which is not claimed without device evidence.
5. **Non-modification boundaries**:
   - Single-NRO writes stay on normalized `sdmc:/switch/*.nro` paths (`UnauthorizedTarget`) and refuse `sdmc:/kaihen/`, shared libraries, system partitions, `sdmc:/hbmenu.nro`, and the running `KaiUpdater.nro`. Self-update is deferred Post-v1 (`#11`) until physical hardware verification.
   - HTTPS and artifact hashes do not independently protect against compromise of the catalog publisher's repository or Pages site.

## Binary footprint

Measured `KaiUpdater.nro` sizes inside `kaiupdater-toolchain:20261127` (`elf2nro`, same NACP and icon), from historical build audits and the [ZIP dependency evaluation](zip-dependency-evaluation.md):

| Build | Size |
|---|---|
| Baseline `v0.1.0` NRO (bundled Noto Sans fallback fonts) | `4,088,623` bytes |
| With embedded `v1/catalog.json` (`16,418` bytes) + Contract 1 `switch-zlib` extractor (`+16,384` bytes) | `4,121,391` bytes |
| Full `C1-C10` + `C12` NRO (10-package catalog, `16,418` bytes) | `4,322,095` bytes |
| Remediated `C1-C10` + `C12` NRO (expanded 62-package embedded catalog, `80,941` bytes) | `4,408,111` bytes (about 4.20 MiB) |
| Same catalog with libzip Contract 1 reader | `4,518,703` bytes (108 KiB more) |

Contract 1 now uses libzip for ZIP and ZIP64 validation and streams Store and Deflate through the existing `switch-zlib`. Physical Switch 2 ZIP installation remains part of the device acceptance gates.

## Audited Platform & Filesystem Semantics

1. **`switch-curl` (`7.69.1-5`, timestamp `2020-03-11`) & Horizon `ssl`**:
   - Symbol inspection confirms `Curl_ssl_libnx` routes TLS through `libounce`'s Horizon `ssl` service (`sslConnectionDoHandshake`, `sslConnectionGetVerifyCertError`).
   - Limitation: TLS cipher suites, TLS 1.3 negotiation, SNI/ALPN, and trusted root CAs depend on Switch 2 firmware's `ssl` system module rather than an independent bundled TLS stack (`Gate G1` prerequisite).
   - Fallback if `Gate G1` fails: switch to `switch-mbedtls` (`2.28.10-1`) with a bundled Mozilla `cacert.pem` (tracked in [`docs/adr/0002-dependencies-networking-json-crypto.md`](adr/0002-dependencies-networking-json-crypto.md)).
2. **Sleep/Wake Socket Recovery**:
   - `nifm` and `libcurl` sockets/DNS cache may go stale after console sleep (`AppletHookType_OnResume`). Resume events signal `AsyncWorker` to rotate its ref-counted `CURLSH*` state on the worker thread; hardware behavior requires `Gate G1` testing.
3. **`libounce` `fs_dev` Rename, Flush & Storage Semantics**:
   - Audited `libounce` `fs_dev.c`: `fsdev_rename` invokes `fsFsRenameFile` (refuses to overwrite an existing destination), `fsdev_fsync` invokes `fsFileFlush`, and `fsdev_statvfs` invokes `fsFsGetFreeSpace`.
   - Consequently `write_file_atomic` / `move_file_safe` preserve `.prev` before swapping and rely on write-ahead journaling + backup retention for **process-crash recovery**. Physical SD FAT32/exFAT **power-loss durability** is not claimed and requires hardware testing in `Gate G2`.

## Milestones

- **`v0.1.0` foundation:** Pinned `[ounce]` toolchain, portable core, `NRO0`/`OUN0`/`NACP` parser, GitHub Releases client, verified downloads, recoverable single-NRO transactions, Horizon-styled controller UI, and reproducible release packaging. Legacy `repos.json` still migrates.
- **C1 (#13) through C10 (#20), plus C12 client work (#12, consolidating #7):** Catalog schema and registry, shared `nro-inspect`, reviewed publication tooling, embedded snapshot and freshness, five-level discovery, bindings, Add App, NACP ordering, Contract 1 ZIP, read-only kaiHEN diagnostics, and the controller surface (filters, source menu, Release Notes). Host and container checks passed. Physical coverage is tracked under #12.
- **C11 (#9):** Managed-Resource ZIP, deferred Post-v1. Not in this binary.
- **Self-update (#11):** Deferred Post-v1 pending physical hardware verification.
- **Console acceptance (#12):** The direct NRO update passed after console clock correction. The Single-NRO ZIP update passed on CI commit `a81709ae91315f2b08cf38c4a1260f3a2cce7b7d` after libzip was switched to libounce entropy. The installed Akira 1.0.5 binary and state record matched the catalog member. Add App, other G2 checks, firmware, and the running kaiHEN version remain pending. G1 is optional for v1.0.0. See [`docs/device-acceptance.md`](device-acceptance.md).

## Release Artifacts

Running `make host-test`, `make docker-build`, and `make release` produces:

- `dist/release/KaiUpdater.nro`: Stripped Switch 2 NRO (`OUN0 platform=2`).
- `dist/release/KaiUpdater-v<version>-sd.zip`: Canonical SD archive (`switch/KaiUpdater/KaiUpdater.nro`).
- `dist/release/BUILDINFO.json`: Sanitized build provenance.
- `dist/release/SHA256SUMS`: Release SHA-256 checksums.
- `dist/debug/KaiUpdater-v<version>.elf`: Unstripped ELF debug symbols retained separately.

Pinned dependencies and upstream revisions are recorded in [`UPSTREAM.json`](../UPSTREAM.json). Portlib and font licenses are listed in [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md).

## Experimental Risk Disclosure

KaiUpdater is experimental homebrew for Nintendo Switch 2 (`kaiHEN`). Installing or updating homebrew carries platform, stability, and account risks. KaiUpdater makes no claims of undetectability or ban safety. Use at your own risk.
