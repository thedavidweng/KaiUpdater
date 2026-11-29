# ADR 0002: Language, Networking, JSON, Hashing, and Archive Dependencies

- **Status:** Accepted
- **Date:** 2026-11-27
- **Updated:** 2026-11-28

## Context

The v0.1.0 foundation uses direct GitHub Releases checks. The following Catalog-First decisions specify C1-C12 work and do not claim that work is implemented.

## Decisions

1. **Language:** **C++20** (`-std=c++20`, `-fno-exceptions`, `-fno-rtti` on Switch 2 target; `-std=c++20` on host tests). Supported cleanly by devkitA64 GCC `15.2.0-7`, macOS Clang, and Linux GCC/Clang.
2. **HTTP / TLS:** **`switch-curl` (`7.69.1-5`, timestamp `2020-03-11`)** on Switch 2. Container audit (`aarch64-none-elf-nm`) verified that devkitPro's `switch-curl` compiles the `Curl_ssl_libnx` backend routing TLS through Horizon OS's native `ssl` service (`sslInitialize`, `sslConnectionDoHandshake`, `sslConnectionGetVerifyCertError`). KaiUpdater enforces `CURLOPT_SSL_VERIFYPEER=1L`, `CURLOPT_SSL_VERIFYHOST=2L`, `CURLOPT_UNRESTRICTED_AUTH=0L`, and restricts `Authorization: Bearer` headers strictly to trusted `https://api.github.com/` URLs. `CURLSH*` share handles are reference-counted across active requests and reset exclusively on the worker thread before network teardown.
3. **JSON:** **Vendored `yyjson` (`0.12.0`, MIT)** in `third_party/yyjson/`. Two-file C library with zero external dependencies, deterministic memory footprint, and identical behavior on host and Switch 2.
4. **SHA-256:** **Self-contained portable SHA-256** inside `src/core/sha256.cpp`, verified against NIST test vectors and OpenSSL / Python `hashlib` so checksum verification runs identically in host tests and on Switch 2 with zero platform drift.
5. **Catalog networking (C6, #18):** Fetch `v1/catalog.json` from one fixed official GitHub Pages HTTPS origin with `If-None-Match`. Validate the entire document before atomic cache replacement. Never poll GitHub REST per app for catalog-covered apps. Direct GitHub API calls are reserved for custom repositories, uncataloged forks, uncataloged Add App, and explicitly opened Release Notes.
6. **Redirects and Server Clock (C6):** `CurlHttpClient` `header_cb` must clear accumulated headers whenever an `HTTP/` status line begins, so only the final response headers survive redirects. Parse the final HTTPS `Date` on both 200 and 304 as `server_now`; use it for the approximately six-hour refresh cadence and require `server_now - generated_at <= 72h` and `server_now - pkg.last_verified_at <= 72h` for automatic batch updates. Disable automatic batch updates when freshness cannot be established. Repeated failures never extend freshness.
7. **Embedded snapshot (C6):** Commit a validated baseline `v1/catalog.json` and embed it with `Makefile` `bin2s`, like the fallback `.ttf` fonts, without RomFS. Audit the embedded snapshot with `scripts/audit-artifacts.sh`.
8. **Host catalog generator (C3-C5):** Use Python 3 standard libraries `urllib`, `json`, `hashlib`, `zipfile`, `pathlib`, `subprocess`, and `datetime`, invoking the single authoritative C++ `nro-inspect` host CLI built by `make nro-inspect`. Batch GitHub GraphQL queries with automatic REST fallback.
9. **ZIP library (C9, #8):** Contract 1 uses a streaming Store/Deflate reader on the already-linked `switch-zlib` (`1.3.1-1`). `switch-libarchive` (`3.7.2-7`, BSD-2-Clause) was measured and rejected: linking `archive_read_new`, `archive_read_support_format_zip`, `archive_read_open_filename`, `archive_read_next_header`, and `archive_read_data` also pulls `libbz2`, `liblzma`, `liblz4`, `libzstd`, and `libexpat`. Measured `KaiUpdater.nro` sizes inside `kaiupdater-toolchain:20261127` (`elf2nro`, same NACP and icon):
   - Baseline before the ZIP reader: `4,088,623` bytes.
   - `switch-zlib` reader (`zip_nro_extractor.cpp` using `<cstdio>` + `zlib`, `make docker-build`): `4,105,007` bytes (`+16,384` bytes, one 16 KiB page).
   - `switch-libarchive` `3.7.2-7` probe (`archive_read_support_format_zip`): `+311,296` bytes additional static-link overhead even with `--gc-sections` active in `switch.specs`.
   The `switch-libarchive` link is disproportionate when Contract 1 only requires Store and Deflate, which `switch-zlib` already provides in 16 KiB.
10. **Integrity and signing:** Each catalog entry carries SHA-256 verified against downloaded bytes. Locally computed hashes for digest-less custom repositories are non-authenticated integrity checks and must be labeled accordingly. V1 relies on the fixed HTTPS origin, strict TLS, schema and URL validation, local artifact SHA-256, and recoverable transactions. Detached Ed25519 signing is not a v1 blocker unless zero-custom-crypto, low-overhead support fits cleanly. HTTPS and artifact hashes do not independently mitigate compromise of the catalog publisher's repository or Pages site.

## Consequences & Hardware Assumptions

- `switch-curl` (`7.69.1-5` / `Curl_ssl_libnx`) depends on Horizon OS's system TLS stack (`23.0.1+`) for cipher suites, SNI, ALPN, and root CA bundles when connecting to `api.github.com` and `objects.githubusercontent.com`. This remains **an explicit hardware assumption** until verified in Gate G1 on a physical console. If Horizon's `ssl` service lacks TLS cipher or root CA support for GitHub CDN endpoints, the fallback path is switching to `switch-mbedtls` (`2.28.10-1`, Apache-2.0) with a bundled Mozilla CA store (`cacert.pem`).
- Switch 2 sleep/wake and Wi-Fi reconnect invalidate pooled connections and DNS cache; resume hooks signal `AsyncWorker` to rotate its ref-counted `CURLSH*` state on the worker thread without racing in-flight requests.
