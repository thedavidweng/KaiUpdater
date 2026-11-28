# KaiUpdater Domain Glossary

Canonical terms used across specifications, ADRs, issues, code, and tests. Do not introduce synonyms for these domain concepts.

## Core Entities

- **Repository Entry**: A v0.1.0 configured source in `repos.json`, defining `name`, `repo`, `asset`, `type`, target and optional release and checksum settings. Target custom repositories remain separate from reviewed catalog sources.
- **Release Metadata**: Parsed GitHub Releases API payload containing `release_id`, `tag_name`, `name`, `body`, `prerelease`, `draft`, `published_at`, and `assets[]`.
- **Asset Candidate**: A release asset matching a Repository Entry's `asset` glob pattern.
- **Installation Record**: An entry in `state.json` recording release and asset IDs, tag, name, installed paths, SHA-256, and installation time. V0.1.0 keys it by repository and target; C7 migrates it losslessly to `canonical_target_rel`.
- **External Modification**: Condition where the on-disk SHA-256 of an installed file differs from its `Installation Record`, invalidating the cached `release_tag` so `NACP` version detection takes precedence.
- **Staging Area**: Isolated temporary directory (`sdmc:/config/kaiupdater/tmp/`) where downloads and checksum verification complete before touching any destination file.
- **Transaction Journal**: Persisted recovery file (`sdmc:/config/kaiupdater/journal.json`, `schema_version = 2`) recording the in-flight phase (`prepared`, `promoting`, `promoted`, `committed`), transaction id, target path, exact staging and backup paths, and expected SHA-256. A crashed replace may also leave `journal.json.prev` (last committed bytes) and `journal.json.tmp` (uncommitted replacement). The same sidecar rule applies to `state.json`.
- **Update Status**: The v0.1.0 enum is `NotChecked`, `UpToDate`, `UpdateAvailable`, `NotInstalled`, `LocalNewer`, `UnknownVersion`, `AmbiguousAsset`, `RateLimited`, or `CheckError`. C8 targets nine statuses: `Update available`, `Up to date`, `Installed newer`, `Different build / replaced asset`, `Version order unknown`, `Source confirmation required`, `Unsupported package/asset`, `Stale metadata`, and `Update check failed`.
- **Protected Path**: Paths under `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/config/kaiupdater/`, `sdmc:/hbmenu.nro`, `sdmc:/switch/hbmenu.nro`, system partitions, and the running `KaiUpdater.nro` binary.

## Catalog-First terms (planned)

- **Catalog Snapshot**: A validated online, cached, or embedded catalog document.
- **Catalog Package Record**: The published metadata and verified artifact hashes for one package.
- **Source Registry**: Human-reviewed repository identities in `catalog/sources.json`.
- **Package Override**: Human-reviewed selection and package-specific rules in `catalog/overrides.json`.
- **Source Binding**: Persisted association of an installation target with a selected package and repository identity.
- **`canonical_target_rel`**: Normalized SD-relative target path, the C7 primary key for bindings and installation state.
- **Server Clock**: Time obtained from the final HTTPS response `Date`.
- **Freshness Window**: The 72-hour maximum catalog and per-package age for automatic batch updates.
- **Single-NRO ZIP**: A ZIP whose one declared, validated NRO is installed through the normal transaction.
- **Managed-Resource ZIP**: A deferred post-v1 package with reviewed resource mappings and ownership.
- **kaiHEN Release Fingerprint**: CI-generated hashes of SD-relative kaiHEN release files used for read-only identification.

## Binary & Platform Terms

- **NRO0**: Homebrew NRO file header starting at offset `0x10` (`magic == "NRO0"`), holding total executable binary size (`nro_size` at `0x18`).
- **OUN0**: `NroOunceInfo` extension record after `MOD0` (`platform == 2` for Switch 2 `libounce`).
- **ASET / NACP**: Trailing NRO asset container (`"ASET"` at `nro_size`) holding embedded 256×256 JPEG icon, `Control.nacp` (`display_version` at `0x3060`), and optional RomFS.
