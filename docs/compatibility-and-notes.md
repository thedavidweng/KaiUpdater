# KaiUpdater — Compatibility, Verified Behavior & Technical Notes

This document tracks verified vs. unverified behavior, explicit runtime assumptions, build artifacts, and risk disclosures.

## Verification Status Summary

| Layer | Status | Scope / Evidence |
|---|---|---|
| **Portable Core (`make host-test`)** | Pending implementation | Host unit tests on macOS / Linux (C++20) |
| **Switch 2 Cross-Build (`make docker-build`)** | Pending implementation | Pinned `devkita64:20260219` + `libounce 20261127-1` + `audit-artifacts.sh` |
| **Physical Switch 2 Hardware (`Gate G1 / G2`)** | **Not yet tested** | Requires physical console running `kaiHEN` ([`docs/device-acceptance.md`](device-acceptance.md)) |

## Explicit Runtime Assumptions Requiring Hardware Validation

1. **Horizon `ssl` Service via `switch-curl` (`Curl_ssl_libnx`)**:
   - `switch-curl 7.69.1-5` links against `libounce`'s `ssl` service wrapper (`sslInitialize`, `sslConnectionDoHandshake`, `sslConnectionGetVerifyCertError`).
   - Assumption: Switch 2 firmware `23.0.1+` `ssl` service verifies `api.github.com` and `objects.githubusercontent.com` TLS certificates with `CURLOPT_SSL_VERIFYPEER=1L` and `CURLOPT_SSL_VERIFYHOST=2L`.
   - Mitigation if broken on hardware: switch to `switch-mbedtls` (`2.28.10-1`) with a bundled Mozilla `cacert.pem` (tracked in [`docs/adr/0002-dependencies-networking-json-crypto.md`](adr/0002-dependencies-networking-json-crypto.md)).
2. **Sleep/Wake Socket Recovery**:
   - `nifm` and `libcurl` sockets/DNS cache may go stale after console sleep (`AppletHookType_OnResume`). Requires hardware verification of `nifm` re-probe and handle reset.
3. **`sdmc:` Rename & Rollback Semantics**:
   - Horizon `fs` / `newlib` `fs_dev` `rename()` behavior across `sdmc:/config/kaiupdater/tmp/` and `sdmc:/switch/...` when files exist or overwrite is attempted must be verified on real `sdmc:` storage.

## Release Artifacts

Running `make host-test`, `make docker-build`, and `make release` produces:
- `dist/release/KaiUpdater.nro` — Stripped Switch 2 NRO (`OUN0 platform=2`)
- `dist/release/KaiUpdater-v<version>-sd.zip` — Canonical SD archive (`switch/KaiUpdater/KaiUpdater.nro`)
- `dist/release/BUILDINFO.json` — Sanitized build provenance
- `dist/release/SHA256SUMS` — Release SHA-256 checksums
- `dist/debug/KaiUpdater-v<version>.elf` — Unstripped ELF debug symbols retained separately

## Risk Disclosure

KaiUpdater is experimental homebrew for Nintendo Switch 2 (`kaiHEN`). Installing or updating homebrew carries platform, stability, and account risks with no claims of undetectability or ban safety.
