# ADR 0003: Version Resolution, Local Inventory, and Ambiguity/Downgrade Policy

- **Status:** Accepted
- **Date:** 2026-11-27

## Context

Upstream GitHub repositories do not follow a uniform tagging or NACP versioning scheme: tags may include leading `v` or platform suffixes (`v1.6.2-ns2`), prereleases exist, NACP `display_version` (`0x3060`) may lag or omit suffixes, and releases may contain multiple `.nro` or `.zip` assets.

## Decision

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
