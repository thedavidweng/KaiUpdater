# KaiUpdater Domain Glossary

Canonical terms used across specifications, ADRs, issues, code, and tests. Do not introduce synonyms for these domain concepts.

## Core Entities

- **Repository Entry**: A configured GitHub source: `name`, `repo`, `asset`, `type`, target, and optional release and checksum settings. Reviewed catalog packages and custom repositories are separate sources. A legacy `repos.json` row is one Repository Entry and is migrated, not left as the live store.
- **Release Metadata**: Parsed GitHub Releases API payload containing `release_id`, `tag_name`, `name`, `body`, `prerelease`, `draft`, `published_at`, and `assets[]`. Fetched for custom repositories, Add App, and an opened Release Notes view. Catalog packages do not poll this API per app.
- **Asset Candidate**: A release asset matching a Repository Entry's `asset` glob pattern.
- **Installation Record**: An entry in `state.json` (`schema_version = 2`) recording release and asset IDs, tag, name, installed paths, NACP version, SHA-256, and installation time. Keyed by `canonical_target_rel`. `schema_version = 1` and older composite keys load and migrate losslessly.
- **External Modification**: Condition where the on-disk SHA-256 of an installed file differs from its `Installation Record`, invalidating the cached `release_tag` so `NACP` version detection takes precedence.
- **Staging Area**: Isolated temporary directory (`sdmc:/config/kaiupdater/tmp/`) where downloads and checksum verification complete before touching any destination file.
- **Transaction Journal**: Persisted recovery file (`sdmc:/config/kaiupdater/journal.json`, `schema_version = 2`) recording the in-flight phase (`prepared`, `promoting`, `promoted`, `committed`), transaction id, target path, exact staging and backup paths, and expected SHA-256. A crashed replace may also leave `journal.json.prev` (last committed bytes) and `journal.json.tmp` (uncommitted replacement). The same sidecar rule applies to `state.json`.
- **Update Status**: Installer enum `NotChecked`, `UpToDate`, `UpdateAvailable`, `NotInstalled`, `LocalNewer`, `UnknownVersion`, `AmbiguousAsset`, `RateLimited`, or `CheckError`, plus catalog outcomes surfaced as `Update available`, `Up to date`, `Installed newer`, `Different build / replaced asset`, `Version order unknown`, `Source confirmation required`, `Unsupported package/asset`, `Stale metadata`, and `Update check failed`.
- **Protected Path**: Paths under `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/config/kaiupdater/`, `sdmc:/hbmenu.nro`, `sdmc:/switch/hbmenu.nro`, system partitions, and the running `KaiUpdater.nro` binary.

## Catalog-First terms

- **Catalog Snapshot**: A validated catalog document, taken from the online refresh, the SD cache (`catalog_v1.json`), or the embedded `bin2s` baseline, in that order.
- **Catalog Package Record**: The published metadata and verified artifact hashes for one package in `catalog/v1/catalog.json`.
- **Source Registry**: Human-reviewed repository identities in `catalog/sources.json`.
- **Package Override**: Human-reviewed selection and package-specific rules in `catalog/overrides.json`.
- **Source Binding**: Persisted association of one `canonical_target_rel` with a selected package or custom repository. Stored in `bindings.json`.
- **`canonical_target_rel`**: Normalized SD-relative target path, the primary key for bindings and installation state.
- **Server Clock**: Time obtained from the final HTTPS response `Date` on catalog HTTP 200 or 304, after redirect headers are cleared.
- **Freshness Window**: The 72-hour maximum age of catalog `generated_at` and per-package `last_verified_at`, measured against the Server Clock, for automatic batch updates.
- **Single-NRO ZIP**: Contract 1 package (`#8`). A ZIP whose one declared `.nro` member is extracted with `switch-zlib` and installed through `TransactionInstaller`.
- **Managed-Resource ZIP (Contract 2)**: Deferred Post-v1 (`#9`, C11). A reviewed package with resource mappings and ownership. Not implemented. Do not describe it as installable.
- **Add App**: Console `swkbd` flow that accepts `owner/repo` or a GitHub release URL and installs one verified `.nro` not already covered by a binding.
- **kaiHEN Release Fingerprint**: CI-generated hashes of SD-relative kaiHEN release files used for read-only identification. Compared locally; never written back.
- **kaiHEN Diagnostics**: Read-only report of `libkaihen` `HenStatus` (16-byte layout, forward-compatible with the compiled `HEN_PROTOCOL_VERSION`), the SD fingerprint, and `sdmc:/kaihen/system.json` shared libraries. Inspection only.

## Binary & Platform Terms

- **NRO0**: Homebrew NRO file header starting at offset `0x10` (`magic == "NRO0"`), holding total executable binary size (`nro_size` at `0x18`).
- **OUN0**: `NroOunceInfo` extension record after `MOD0` (`platform == 2` for Switch 2 `libounce`).
- **ASET / NACP**: Trailing NRO asset container (`"ASET"` at `nro_size`) holding embedded 256×256 JPEG icon, `Control.nacp` (`display_version` at `0x3060`), and optional RomFS.
- **Self-update**: Deferred Post-v1 (`#11`). Replacement of the running `KaiUpdater.nro` stays a Protected Path until physical Switch 2 hardware verifies it. Not part of C1-C10 or C12.
