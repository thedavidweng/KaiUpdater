# KaiUpdater: Compatibility, Behavior & Technical Notes

This document holds the verification status, architecture, update safety guarantees, platform notes, build artifact details, and risk disclosures referenced from [`README.md`](../README.md). Field-by-field configuration lives in [`docs/configuration.md`](configuration.md).

## Verification Status Summary

| Layer | Status | Scope / Evidence |
|---|---|---|
| **Portable Core & UI State (`make host-test`, `make host-test-sanitizers`, `tests/verify_sha256.py`)** | **Verified on host (Linux & macOS)** | C++20 suites (`test_core_foundation`, `test_repo_state`, `test_github_client`, `test_installer`, `test_updater_shell`, `test_lifecycle`, `test_smoke`), ASan/UBSan/TSan runs, and Python `hashlib`/OpenSSL SHA-256 parity |
| **Switch 2 Cross-Build (`make docker-build`)** | **Verified in container** | Pinned `devkita64:20260219` + `libounce 20261127-1`; `audit-artifacts.sh` verified `OUN0 (platform=2, ver=1)`, `NACP`, `.debug_info`/`.symtab`, zero Switch 1/`OunceVK` linkage, and TLS policy |
| **Horizon-styled UI screenshots** | **Rendered on host** | README screenshots come from the real `FramebufferRenderer` and `UpdaterController` compiled on macOS with sample data and the bundled Noto Sans font; on-console appearance with `pl:u` shared fonts is part of `Gate G1` |
| **Physical Switch 2 Hardware (`Gate G1 / G2`)** | **Not yet tested** | Tracked in Issue `#12` ([`docs/device-acceptance.md`](device-acceptance.md)); cross-compilation does **not** prove runtime compatibility |

## Architecture

The diagram describes the v0.1.0 foundation. C1-C12 specify the planned static CI catalog, local discovery, single shared NRO inspection CLI, and read-only kaiHEN diagnostics; see [catalog governance](catalog-governance.md).

```
+-------------------------------------------------------------------+
|  Switch 2 UI & Platform Layer (src/platform/)                     |
|  - libounce linear Framebuffer + switch-freetype + pl:u fonts     |
|  - Horizon System Settings layout (shared with KaiLocale)         |
|  - switch-libjpeg-turbo (embedded NRO icon decode)                |
|  - pad + touch + applet hooks (dock/undock, focus, exit lock)     |
|  - switch-curl (Horizon ssl TLS verification) + socket + nifm     |
+---------------------------------+---------------------------------+
                                  | Narrow abstract interfaces
                                  v (include/kaiupdater/platform_services.hpp)
+-------------------------------------------------------------------+
|  Portable C++20 Core (src/core/, include/kaiupdater/)             |
|  - UpdaterController + UiLayout: input, view state, hit targets   |
|  - AsyncWorker: non-blocking HTTP/FS on a worker thread           |
|  - NroParser: NRO0 / MOD0 / OUN0 / ASET / NACP display_version    |
|  - VersionResolver: SemVer + prefix/suffix norm + downgrade guard |
|  - RepoConfig & AppState: yyjson repos.json / config.json / state |
|  - GitHubClient: Releases API, ETag/Last-Modified cache, rate-    |
|    limit budget, bounded streaming downloads, SHA256SUMS/digest   |
|  - TransactionInstaller: staging, validation, backup, journal,    |
|    commit, rollback, startup recovery, Protected Path guard       |
+-------------------------------------------------------------------+
```

Key decisions are recorded in [`docs/adr/`](adr/):

- [`ADR 0001`](adr/0001-renderer-and-ui-stack.md): `libounce` linear `Framebuffer` + `switch-freetype` + `libjpeg-turbo`
- [`ADR 0002`](adr/0002-dependencies-networking-json-crypto.md): C++20, `switch-curl` (Horizon `ssl`), `yyjson`, portable SHA-256, deferred `libarchive`
- [`ADR 0003`](adr/0003-version-inventory-and-state-model.md): `NACP` + state version resolution and ambiguity/downgrade policy
- [`ADR 0004`](adr/0004-safe-transaction-and-self-update-policy.md): staging, transaction journal, Protected Paths, and the self-update boundary

## Update Correctness & Safety Guarantees

1. **Local version detection & record invalidation**:
   - Inspects `NRO0` -> `ASET` -> `NACP` `display_version` (`0x3060`) and `MOD0`/`OUN0` platform metadata (`Switch2` vs `Switch1`/unknown).
   - Cross-checks on-disk SHA-256 against `state.json`; if a file was modified externally, the stale `Installation Record` is invalidated and the `NACP` version takes precedence.
2. **Explicit version & asset semantics**:
   - Compares normalized SemVer (`v` prefix and known platform suffixes stripped only for ordering) plus release/asset ID and digest change detection (`AssetChanged`).
   - Never silently picks among multiple matching assets (`AmbiguousAsset`), never ignores a missing configured `sha256_asset` (`MissingChecksumManifest`), never silently downgrades (`LocalNewer`), and excludes unverified assets from batch updates (`Y`). Batch updates also require `Fresh` or `ValidatedNotModified` release metadata; `StaleCache` and `StaleOnRateLimit` stay out of the unattended batch.
3. **Verified network & checksums**:
   - Enforces `CURLOPT_SSL_VERIFYPEER=1`, `CURLOPT_SSL_VERIFYHOST=2`, `CURLOPT_UNRESTRICTED_AUTH=0`, bounded request sizes, streaming downloads, cancellation, `ETag`/`If-None-Match`, and `Retry-After` / secondary rate-limit cooldowns.
   - Verifies SHA-256 against the GitHub API `asset.digest` (`sha256:...`) and/or `sha256_asset` manifests (`SHA256SUMS`).
4. **Recoverable write-ahead file transactions**:
   - Checks SD free space -> downloads to `tmp/` -> verifies size, SHA-256, and Switch 2 `NRO0`/`MOD0`/`OUN0`/`ASET` -> revalidates the target hash -> writes `Prepared` journal -> backs up the existing `.nro` -> writes `Promoting` journal -> swaps the staged file (`fsdev_rename`-safe `.prev` preservation) -> writes `Promoted` journal -> commits `state.json` -> writes `Committed` journal -> removes backup and journal. Cleanup failure keeps the `Committed` journal.
   - Startup recovery reconciles `journal.json` and `state.json` with their `.prev` and `.tmp` sidecars before deciding the store is clean. The commit point is the rename onto the primary name. Corrupt journals, unreadable `state.json`, and targets matching neither hash are preserved, and `recovery_required` blocks new writes and inventory invalidation. Process-crash recovery is distinct from hardware power-loss durability on FAT32/exFAT (`sdmc:`), which is not claimed without device evidence.
5. **Non-modification boundaries**:
   - Restricts `v0.1.0` single-NRO writes to normalized `sdmc:/switch/*.nro` paths (`UnauthorizedTarget`) and refuses writes to `sdmc:/kaihen/`, shared libraries, system partitions, `sdmc:/hbmenu.nro`, or the running `KaiUpdater.nro` (self-update is deferred post-v1 pending hardware validation).

Planned C6 uses the final HTTPS `Date` on 200 or 304 as the Server Clock and requires both catalog and package verification age to be at most 72 hours for automatic batch updates. Unavailable freshness disables automatic batch updates. HTTPS and artifact hashes do not independently protect against compromise of the catalog publisher's repository or Pages site. C9 permits only validated Single-NRO ZIP transactions; Managed-Resource ZIP is deferred post-v1. C10 plans read-only `libkaihen` protocol v7 and v13+ status and `sdmc:/kaihen/system.json` inspection.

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

- **`v0.1.0`**: Pinned `[ounce]` toolchain, portable core, `NRO0`/`OUN0`/`NACP` parser, `repos.json`/`config.json`/`state.json`, GitHub Releases client with ETag and rate-limit awareness, verified downloads, recoverable single-NRO and batch updates, Horizon-styled controller UI, and reproducible release packaging.
- **C1 (#13):** Architecture and ADR migration.
- **C2 (#14), C3 (#15):** Catalog schema, registry and eligibility; shared NRO parser and host CLI.
- **C4 (#16), C5 (#17), C6 (#18):** Reviewed source discovery, incremental catalog publication, embedded snapshot and freshness.
- **C7 (#10), C8 (#19):** Local discovery, bindings and Add App; extended version ordering and explicit reinstall.
- **C9 (#8), C10 (#20):** Single-NRO ZIP and binary-size audit; read-only kaiHEN diagnostics.
- **C11 (#9):** Managed-Resource ZIP, deferred post-v1.
- **C12 (#12, consolidating #7):** Custom source UX, Release Notes, polish, and physical Gates G1/G2.
- **Self-update (#11):** Deferred post-v1 pending physical hardware verification.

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
