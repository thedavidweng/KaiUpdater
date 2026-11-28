# ADR 0003: Version Resolution, Local Inventory, and Ambiguity/Downgrade Policy

- **Status:** Accepted
- **Date:** 2026-11-27
- **Updated:** 2026-11-28

## Context

Upstream GitHub repositories do not follow a uniform tagging or NACP versioning scheme: tags may include leading `v` or platform suffixes (`v1.6.2-ns2`), prereleases exist, NACP `display_version` (`0x3060`) may lag or omit suffixes, and releases may contain multiple `.nro` or `.zip` assets.

## Decision

The numbered baseline below describes v0.1.0. The Catalog-First decisions following it supersede manual-only inventory and SemVer-only ordering as C2-C10 are implemented.

1. **Local Version Resolution:**
   - Parse `NRO0` (`nro_size` at `0x18`), `MOD0`/`OUN0` (detect `Switch2` vs `Switch1` vs `Unknown`), and `ASET` -> `NACP` `display_version` (`0x3060`, 16 bytes) and `NacpLanguageEntry` title/author.
   - Maintain `sdmc:/config/kaiupdater/state.json` (`Installation Record` with `release_id`, `release_tag`, `asset_id`, `asset_name`, `installed_paths`, `installed_sha256`).
   - On every inventory scan, compute the SHA-256 of the on-disk target file. If the digest does not match `installed_sha256`, **invalidate** the stale `Installation Record` and fall back to `NACP` `display_version`.
2. **Version Ordering:**
   - Normalize optional leading `v`/`V` and known trailing platform tokens (`-ns2`, `-switch2`, `+switch2`) for SemVer comparison (`major.minor.patch[-prerelease]`).
   - Treat prerelease tags (`-alpha`, `-beta`, `-rc.1`, etc.) as strictly older than the matching stable release.
   - If either local or remote version cannot be parsed as SemVer, report `UnknownVersion` rather than guessing; if `local > remote`, report `LocalNewer` and block automatic/batch downgrade.
3. **Asset Selection:**
   - Match `Repository Entry.asset` (`*`, `?` glob) against release assets.
   - If `0` or `>1` assets match, set `AmbiguousAsset` and refuse silent selection.

## Consequences

- Batch update ("Y") only updates entries unambiguously classified as `UpdateAvailable` with valid `UpdateTarget` and non-ambiguous asset selection.
- Users can still inspect `LocalNewer` / `UnknownVersion` / `AmbiguousAsset` details in the UI with clear actionable status messages.

## Catalog-First decisions

- **Governance (C2, C4, C5):** Track A discovers sources and proposes PRs to `catalog/sources.json` and `catalog/overrides.json`; human review is required. Each source records immutable `github_repo_id` and `owner/repo`. Track B refreshes `v1/catalog.json` incrementally about every six hours. Snapshot precedence is online-refreshed, cached SD, then embedded `bin2s` snapshot.
- **Discovery (C7, #10):** Scan `sdmc:/switch/*.nro` and `sdmc:/switch/<app>/*.nro`, excluding KaiUpdater config, staging, and Protected Paths. Cache hashes by `(path, size, mtime)` and re-hash before installation. Identify in this order: (1) persisted Source Binding from `canonical_target_rel` to `package_id`, `github_repo_id`, and `repo_slug`; (2) unique exact NRO SHA-256, requiring selection when multiple repositories ship the same hash; (3) normalized NACP title and author, requiring explicit confirmation with repository URL, channel, and all ambiguous forks before the first update, and excluded from batch until confirmed; (4) filename suggestion, never automatic replacement; (5) manual binding, custom repository, or `swkbd` Add App.
- **Identity and migration (C7):** Replace the legacy `"<repo>|<canonical_target>"` composite key with normalized SD-relative `canonical_target_rel` as the primary key for bindings and `state.json`. Treat `package_id`, `github_repo_id`, and `repo_slug` as mutable attributes, preserving records across fork switches and upstream restores. Migrate legacy `repos.json` and `state.json` losslessly on load. Keep bindings, custom repositories, catalog, HTTP conditional cache, and installation state logically separate.
- **Version authority (C8, #19):** Compare local NACP `display_version` with the CI-extracted remote NACP `display_version`. Tags are supplementary or clearly labeled best-effort hints for uncataloged custom repositories. Extend `src/core/version.cpp` as the single comparator for strict SemVer including prereleases, numeric dotted versions (`1.9 < 1.10`), and valid eight-digit calendar versions with numeric suffixes (`20261117.1 < 20261128 < 20261128.1`). Normalize `v` and platform tokens. Never compare incompatible families or automatically downgrade. Equal NACP versions with different SHA-256 mean `Different build / replaced asset`, requiring explicit `Reinstall Latest`.
- **Target statuses:** `Update available`, `Up to date`, `Installed newer`, `Different build / replaced asset`, `Version order unknown`, `Source confirmation required`, `Unsupported package/asset`, `Stale metadata`, and `Update check failed`. Fetch Release Notes only when the user opens the modal.
- **Read-only kaiHEN diagnostics (C10, #20):** Use ISC-licensed `libkaihen` calls `kaihenGetRoSession`, `kaihenOpenHomebrewSession`, and `henGetStatus`, handling protocol v7 and v13+ read-only. Compare SD files with CI-generated `ouncebrew/kaihen` multi-file SD-relative fingerprints: legacy flat `20261117.1` and `20261123+` layouts with `sdcard/` stripped. Exclude `bootstrap.bin`, treat `hbmenu.nro` as an optional independent fingerprint, and show all ambiguous matches. Read `sdmc:/kaihen/system.json` for `20261128.1` and later and verify its shared libraries against disk.
