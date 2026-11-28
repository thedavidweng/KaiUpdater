# ADR 0002: Language, Networking, JSON, Hashing, and Archive Dependencies

- **Status:** Accepted
- **Date:** 2026-11-27

## Context

KaiUpdater requires C++ core testability on macOS/Linux, HTTPS communication with GitHub Releases, fast low-memory JSON parsing, SHA-256 verification, and (in `v0.2.0`) secure ZIP extraction — all under MIT-compatible licensing.

## Decisions

1. **Language:** **C++20** (`-std=c++20`, `-fno-exceptions`, `-fno-rtti` on Switch 2 target; `-std=c++20` on host tests). Supported cleanly by devkitA64 GCC `15.2.0-7`, macOS Clang, and Linux GCC/Clang.
2. **HTTP / TLS:** **`switch-curl` (`7.69.1-5`, timestamp `2020-03-11`)** on Switch 2. Container audit (`aarch64-none-elf-nm`) verified that devkitPro's `switch-curl` compiles the `Curl_ssl_libnx` backend routing TLS through Horizon OS's native `ssl` service (`sslInitialize`, `sslConnectionDoHandshake`, `sslConnectionGetVerifyCertError`). KaiUpdater enforces `CURLOPT_SSL_VERIFYPEER=1L`, `CURLOPT_SSL_VERIFYHOST=2L`, `CURLOPT_UNRESTRICTED_AUTH=0L`, and restricts `Authorization: Bearer` headers strictly to trusted `https://api.github.com/` URLs. `CURLSH*` share handles are reference-counted across active requests and reset exclusively on the worker thread before network teardown.
3. **JSON:** **Vendored `yyjson` (`0.12.0`, MIT)** in `third_party/yyjson/`. Two-file C library with zero external dependencies, deterministic memory footprint, and identical behavior on host and Switch 2.
4. **SHA-256:** **Self-contained portable SHA-256** inside `src/core/sha256.cpp`, verified against NIST test vectors and OpenSSL / Python `hashlib` so checksum verification runs identically in host tests and on Switch 2 with zero platform drift.
5. **ZIP Extraction (`v0.2.0`):** **`switch-libarchive` (`3.7.2-7`, BSD-2-Clause)**, deferred until `v0.2.0` so `v0.1.0` keeps minimal linkage and audit surface.

## Consequences & Hardware Assumptions

- `switch-curl` (`7.69.1-5` / `Curl_ssl_libnx`) depends on Horizon OS's system TLS stack (`23.0.1+`) for cipher suites, SNI, ALPN, and root CA bundles when connecting to `api.github.com` and `objects.githubusercontent.com`. This remains **an explicit hardware assumption** until verified in Gate G1 on a physical console. If Horizon's `ssl` service lacks TLS cipher or root CA support for GitHub CDN endpoints, the fallback path is switching to `switch-mbedtls` (`2.28.10-1`, Apache-2.0) with a bundled Mozilla CA store (`cacert.pem`).
- Switch 2 sleep/wake and Wi-Fi reconnect invalidate pooled connections and DNS cache; resume hooks signal `AsyncWorker` to rotate its ref-counted `CURLSH*` state on the worker thread without racing in-flight requests.
