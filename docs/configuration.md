# KaiUpdater Configuration Reference

This document lists every `repos.json` field and the files KaiUpdater keeps on the SD card, as referenced from [`README.md`](../README.md).

## On-Disk Layout

All KaiUpdater files on the console live under `sdmc:/config/kaiupdater/`:

| File | Purpose |
|---|---|
| `repos.json` | The apps to manage. KaiUpdater only reads this file. |
| `config.json` | Optional settings, such as `github_token` to raise the API quota from 60 to 5,000 requests per hour. |
| `state.json` | `Installation Record` store (`release_id`, `release_tag`, `asset_id`, `installed_paths`, `installed_sha256`). A crashed replace may leave `state.json.prev` and `state.json.tmp`; startup restores `.prev` and does not treat a missing primary as an empty store. |
| `cache.json` | Conditional request cache (`ETag`, `Last-Modified`, cached release summary, rate-limit reset). Reconstructable; not an installation record. |
| `journal.json` | Active `Transaction Journal` (`schema_version = 2`) used for crash recovery on startup. `journal.json.prev` and `journal.json.tmp` are recovery sidecars, not a second journal. |
| `tmp/` | `Staging Area` and transient backups (`tx_<tx_id>_stage.part`, `tx_<tx_id>_backup.bak`). |

## `repos.json` Schema (`v0.1.0`)

```json
{
  "apps": [
    {
      "name": "KaiLocale",
      "repo": "thedavidweng/kailocale",
      "asset": "KaiLocale.nro",
      "target": "sdmc:/switch/KaiLocale/KaiLocale.nro",
      "sha256_asset": "SHA256SUMS"
    },
    {
      "name": "Warthog",
      "repo": "thedavidweng/warthog-switch2",
      "asset": "*.nro",
      "target": "sdmc:/switch/warthog/warthog.nro"
    }
  ]
}
```

| Field | Required | Description |
|---|---|---|
| `name` | Yes | Display name shown in the app list. |
| `repo` | Yes | GitHub repository in `owner/repo` format. |
| `asset` | Yes | Exact asset filename or glob (`*`, `?`), matched case-sensitively against release assets. |
| `type` | No | `nro` (default in `v0.1.0`) or `zip` (planned in C9). |
| `target` | When `type=nro` | Destination `.nro` path under `sdmc:/switch/`. |
| `extract_to` | Legacy ZIP configuration | Not supported for installation in v0.1.0; C9 uses the reviewed Single-NRO ZIP contract. |
| `version_nro` | Legacy ZIP configuration | Not supported for installation in v0.1.0. |
| `prerelease` | No | `true` to consider non-draft prereleases via `/releases`; default `false` (`/releases/latest`). |
| `sha256_asset` | No | Checksum manifest asset name (for example `SHA256SUMS`), used alongside GitHub's asset `digest`. If set but missing from a release, the update is refused. |

## `config.json`

```json
{
  "github_token": "github_pat_...",
  "request_timeout_sec": 20
}
```

The token is only sent to `https://api.github.com/`. Use a fine-grained token with no extra permissions; public release data needs none.

## Status Labels

| Label | Meaning |
|---|---|
| **Up To Date** | The installed version matches the latest release. |
| **Update Available** | A newer release exists. Eligible for `Y` batch updates when verified. |
| **Not Installed** | The `target` file does not exist yet. |
| **Asset Changed** | Same release tag, but the asset ID or digest changed. Reinstall manually. |
| **Local Newer** / **Unknown Version** | The installed file is newer than, or cannot be compared with, the release. Overwriting needs confirmation. |
| **Ambiguous Asset** | More than one release asset matches `asset`. Use a more specific name. |
| **Missing Checksum** | `sha256_asset` is configured but the release does not include it. |
| **Blocked Target** | `target` is a protected path or outside `sdmc:/switch/*.nro`. |
| **Rate Limited** / **Check Error** | GitHub refused or failed the request. Cached data is shown when available. |

## Planned catalog storage and migration (C6-C8)

The target design separates user Source Bindings, custom repository definitions, cached catalog snapshot, HTTP conditional cache, and `state.json` installation records. Exact new filenames are to be defined during implementation. The normalized SD-relative `canonical_target_rel` replaces the legacy `"<repo>|<canonical_target>"` key; loading legacy `repos.json` and `state.json` must migrate all information losslessly. Repository and package identities remain mutable attributes so changing forks does not orphan an installation. See [catalog governance](catalog-governance.md).
