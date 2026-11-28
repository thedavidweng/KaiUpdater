# KaiUpdater — Compatibility, Verified Behavior & Technical Notes

This document tracks verified vs. unverified behavior, explicit runtime assumptions, build artifacts, and risk disclosures.

## Verification Status Summary

| Layer | Status | Scope / Evidence |
|---|---|---|
| **Portable Core & UI State (`make host-test`, `make host-test-sanitizers`, `tests/verify_sha256.py`)** | **Verified on host (Linux & macOS)** | C++20 suites (`test_core_foundation`, `test_repo_state`, `test_github_client`, `test_installer`, `test_updater_shell`, `test_lifecycle`, `test_smoke`), ASan/UBSan/TSan runs, and Python `hashlib`/OpenSSL SHA-256 parity |
| **Switch 2 Cross-Build (`make docker-build`)** | **Verified in container** | Pinned `devkita64:20260219` + `libounce 20261127-1`; `audit-artifacts.sh` verified `OUN0 (platform=2, ver=1)`, `NACP`, `.debug_info`/`.symtab`, zero Switch 1/`OunceVK` linkage, and TLS policy |
| **Physical Switch 2 Hardware (`Gate G1 / G2`)** | **Not yet tested** | Tracked in Issue `#7` ([`docs/device-acceptance.md`](device-acceptance.md)); cross-compilation does **not** prove runtime compatibility |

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

## Release Artifacts

Running `make host-test`, `make docker-build`, and `make release` produces:
- `dist/release/KaiUpdater.nro` — Stripped Switch 2 NRO (`OUN0 platform=2`)
- `dist/release/KaiUpdater-v<version>-sd.zip` — Canonical SD archive (`switch/KaiUpdater/KaiUpdater.nro`)
- `dist/release/BUILDINFO.json` — Sanitized build provenance
- `dist/release/SHA256SUMS` — Release SHA-256 checksums
- `dist/debug/KaiUpdater-v<version>.elf` — Unstripped ELF debug symbols retained separately

## Risk Disclosure

KaiUpdater is experimental homebrew for Nintendo Switch 2 (`kaiHEN`). Installing or updating homebrew carries platform, stability, and account risks with no claims of undetectability or ban safety.
