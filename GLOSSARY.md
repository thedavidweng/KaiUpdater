# KaiUpdater Domain Glossary

Canonical terms used across specifications, ADRs, issues, code, and tests. Do not introduce synonyms for these domain concepts.

## Core Entities

- **Repository Entry**: One configured software source in `sdmc:/config/kaiupdater/repos.json`, defining `name`, `repo` (`owner/repo`), `asset` (glob pattern), `type` (`nro` or `zip`), `target` (or `extract_to` / `version_nro`), and optional `prerelease` / `sha256_asset` fields.
- **Release Metadata**: Parsed GitHub Releases API payload containing `release_id`, `tag_name`, `name`, `body`, `prerelease`, `draft`, `published_at`, and `assets[]`.
- **Asset Candidate**: A release asset matching a Repository Entry's `asset` glob pattern.
- **Installation Record**: A persisted entry in `sdmc:/config/kaiupdater/state.json` keyed by repository + target path, recording `release_id`, `release_tag`, `asset_id`, `asset_name`, `installed_paths`, `installed_sha256`, and `installed_at`.
- **External Modification**: Condition where the on-disk SHA-256 of an installed file differs from its `Installation Record`, invalidating the cached `release_tag` so `NACP` version detection takes precedence.
- **Staging Area**: Isolated temporary directory (`sdmc:/config/kaiupdater/tmp/`) where downloads and checksum verification complete before touching any destination file.
- **Transaction Journal**: Persisted recovery file (`sdmc:/config/kaiupdater/journal.json`, `schema_version = 2`) recording the in-flight phase (`prepared`, `promoting`, `promoted`, `committed`), transaction id, target path, exact staging and backup paths, and expected SHA-256. A crashed replace may also leave `journal.json.prev` (last committed bytes) and `journal.json.tmp` (uncommitted replacement). The same sidecar rule applies to `state.json`.
- **Update Status**: Resolved state of a Repository Entry:
  - `NotChecked` — no release check performed yet
  - `UpToDate` — installed version matches selected release
  - `UpdateAvailable` — selected release is strictly newer than local version
  - `NotInstalled` — target file does not exist locally
  - `LocalNewer` — local version is strictly newer than selected release (downgrade blocked)
  - `UnknownVersion` — nonstandard tag or missing/unparseable local version prevents automatic ordering
  - `AmbiguousAsset` — zero or multiple release assets match `asset` pattern
  - `RateLimited` — GitHub API returned 403/429 rate-limit exhaustion without usable cache
  - `CheckError` — network, TLS, parse, or HTTP error
- **Protected Path**: Any path under `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/hbmenu.nro`, system partitions, or the running `KaiUpdater.nro` binary (until v1.0.0 verified self-update).

## Binary & Platform Terms

- **NRO0**: Homebrew NRO file header starting at offset `0x10` (`magic == "NRO0"`), holding total executable binary size (`nro_size` at `0x18`).
- **OUN0**: `NroOunceInfo` extension record after `MOD0` (`platform == 2` for Switch 2 `libounce`).
- **ASET / NACP**: Trailing NRO asset container (`"ASET"` at `nro_size`) holding embedded 256×256 JPEG icon, `Control.nacp` (`display_version` at `0x3060`), and optional RomFS.
