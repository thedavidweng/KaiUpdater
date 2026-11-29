# KaiUpdater

A decentralized, GitHub-powered homebrew update manager for Nintendo Switch 2 (`kaiHEN`).

## Scope

- Single standalone native Switch 2 NRO (`switch/KaiUpdater/KaiUpdater.nro`).
- Portable C++20 core (NRO/NACP parsing, repository config, GitHub Releases client with conditional caching and rate-limit awareness, SemVer/tag ordering, SHA-256 verification, and recoverable file transactions).
- Catalog-First client (C1-C10 and C12): a static CI catalog (`catalog/v1/catalog.json`) embedded with `bin2s` and refreshed over HTTPS with conditional `ETag` and a 72-hour `Date` freshness window; five-level discovery of `sdmc:/switch/` homebrew; `canonical_target_rel` keys in `bindings.json`, `custom_repos.json`, and `state.json` v2; Contract 1 Single-NRO ZIP extraction (libzip using `switch-zlib`); `swkbd` Add App; on-demand ETag Release Notes; and read-only `libkaihen` status plus SD fingerprint and `system.json` diagnostics. C11 (Contract 2 Managed-Resource ZIP, `#9`) and hardware-verified self-update (`#11`) stay deferred Post-v1.
- Switch 2 platform layer (`libounce` linear `Framebuffer`, `switch-freetype`, `pl:u` shared fonts, `switch-libjpeg-turbo` icon decode, `switch-curl` over Horizon `ssl`, `socket`, `nifm`, `pad`, `applet`, `swkbd`).
- Out of scope: Switch 1 `libnx`, `OunceVK`, storefront or backend server, `kaiHEN` / `hbmenu` / plugin / system mutation, system partition access, unverified TLS, and self-update before physical hardware verification.

## Build & Test Commands

```sh
# Deterministic host unit tests (macOS or Linux, CMake and zlib headers)
make host-test

# Authoritative host NRO inspection CLI used by the catalog generator
make nro-inspect

# ASan/UBSan plus a separate ThreadSanitizer run
make host-test-sanitizers

# Reproducible native Switch 2 Release build + artifact audit via Docker
make docker-build

# Build inside an already-configured devkitA64 + [ounce] container
make switch2 && ./scripts/audit-artifacts.sh

# Package release artifacts and debug ELF
make release
```

## Non-Negotiable Constraints

1. **Single build & renderer**: Use the single authoritative `Makefile` (`$(DEVKITPRO)/libounce/switch2_rules`) and `libounce` linear `Framebuffer` + `switch-freetype` (`docs/adr/0001-renderer-and-ui-stack.md`). Never add a competing `CMakeLists.txt` or second renderer.
2. **Switch 2 `libounce` only**: Always compile with `-D__SWITCH2__` and link statically against `$(DEVKITPRO)/libounce/lib/libnx.a` (`OUN0` `platform == 2`). Never link Switch 1 `/opt/devkitpro/libnx/` or Switch 1 GPU libraries or `OunceVK`.
3. **Host-testable narrow seam**: Keep `libounce`, `libcurl`, `FreeType`, and `libjpeg-turbo` behind narrow abstract interfaces in `include/kaiupdater/` so core logic is tested deterministically via `make host-test`.
4. **Provenance & licensing**: Never copy source code from GPL-licensed reference projects (`sphaira`, `libget`, `hb-appstore`, `aio-switch-updater`, `wiliwili-plus`). Pin all SDK packages, container digests, vendored code, and fonts in `UPSTREAM.json` and `Dockerfile`.
5. **Security & installation safety**: Never disable TLS certificate verification. Never extract or overwrite destinations directly without staging, hash/format validation, backup, and transaction journaling. Refuse writes to Protected Paths.
6. **Evidence discipline**: Never claim cross-compilation proves runtime compatibility on Switch 2 hardware. Record verified vs pending hardware behavior in `docs/device-acceptance.md` and `docs/compatibility-and-notes.md`.
7. **Catalog and packages**: Use the reviewed static CI catalog and the shared `nro-inspect` parser. Route Contract 1 Single-NRO ZIP, and deferred Contract 2 Managed-Resource ZIP when it lands, through `TransactionInstaller`. Use the pinned libzip reader for ZIP framing and keep archive installation policy in KaiUpdater. `libkaihen` is read-only.

## Agent Docs

- Domain terms: [`GLOSSARY.md`](GLOSSARY.md) (`docs/agents/domain.md`)
- Issue tracker conventions: [`docs/agents/issue-tracker.md`](docs/agents/issue-tracker.md)
- Decisions: [`docs/adr/`](docs/adr/)
- Catalog specification: [`docs/catalog-governance.md`](docs/catalog-governance.md)
- ZIP dependency updates and compatibility evidence: [`docs/zip-dependency-evaluation.md`](docs/zip-dependency-evaluation.md)
