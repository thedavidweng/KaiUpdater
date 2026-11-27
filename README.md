# KaiUpdater

A lightweight Nintendo Switch 2 homebrew updater for **kaiHEN** (`libounce`).  
Add custom GitHub repositories in a single JSON file, check the latest releases directly on your console, and update `.nro` homebrew apps in place without removing your microSD card.

> [!NOTE]
> This repository is currently a design & specification placeholder (`init`). Implementation has not started yet.

---

## Features

- **Custom GitHub Repo List**: Configure any number of GitHub repositories (`owner/repo`) via `sdmc:/config/kaiupdater/repos.json`.
- **Automatic Local Version Detection**: Reads the embedded `NACP` `display_version` directly from each installed `.nro` on your SD card (no separate version manifest required), with fallback to a local state cache for apps whose release tags differ from NACP strings.
- **One-Click Check & Update**:
  - Queries `https://api.github.com/repos/<owner>/<repo>/releases/latest` for the newest tag, release notes, and matching asset.
  - Supports both **standalone `.nro` assets** (written directly to the target path) and **`.zip` release archives** (extracted to the configured root/target directory while preserving existing saves and configs).
- **Batch or Single App Update**: Check all configured apps at once, inspect what has a newer release, and update individually or all at once.
- **Safe Replacement & Save Preservation**:
  - Downloads to a temporary file first and verifies size / optional SHA-256 checksum before replacing the target `.nro`.
  - Never deletes existing save folders, `loader.cfg`, or user configuration files inside app directories.
- **Optional Self-Update**: Can check its own GitHub repository and stage an update safely without corrupting the running binary.

---

## Requirements

- Nintendo Switch 2 running **kaiHEN** (with `nx-hbloader` / `nx-hbmenu`).
- Wi-Fi / Ethernet connection on the console.
- SD card with `sdmc:/config/kaiupdater/repos.json` configured.

---

## Planned Installation

1. Download `KaiUpdater.nro` from Releases.
2. Copy it to `sdmc:/switch/KaiUpdater/KaiUpdater.nro`.
3. Create `sdmc:/config/kaiupdater/repos.json`.
4. Launch **KaiUpdater** from Homebrew Menu.

---

## Configuration (`sdmc:/config/kaiupdater/repos.json`)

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
    },
    {
      "name": "NX2 BreRun",
      "repo": "byizmysh/nx2-brerun",
      "asset": "*.nro",
      "target": "sdmc:/switch/nx2-brerun/nx2-brerun.nro"
    },
    {
      "name": "nx2-flow",
      "repo": "Olmectron/nx2-flow",
      "asset": "nx2-flow-*.zip",
      "type": "zip",
      "extract_to": "sdmc:/",
      "version_nro": "sdmc:/switch/nx2-flow/nx2-flow.nro"
    }
  ]
}
```

### Field Reference

| Field | Required | Description |
| --- | --- | --- |
| `name` | Yes | Display name shown in the UI. |
| `repo` | Yes | GitHub repository in `owner/repo` format. |
| `asset` | Yes | Asset filename or glob pattern to match in the latest GitHub release (e.g. `*.nro`, `nx2-flow-*.zip`). |
| `type` | No | `nro` (default) or `zip`. |
| `target` | When `type=nro` | Destination path on SD card for the downloaded `.nro`. |
| `extract_to` | When `type=zip` | Target directory to extract the zip archive into (e.g. `sdmc:/` for zips containing `switch/<app>/...`, or `sdmc:/switch/<app>/` for flat zips). |
| `version_nro` | When `type=zip` | Path to the `.nro` used to read the local `NACP` version string. |
| `prerelease` | No | `true` to include pre-releases (uses `/releases` instead of `/releases/latest`). Default: `false`. |
| `sha256_asset` | No | Optional checksum asset name (e.g. `SHA256SUMS`) to verify the download before installing. |

---

## Planned Controls

- **D-Pad / Left Stick**: Navigate app list
- **A**: Update selected app (or view release notes)
- **X**: Check all repositories for updates
- **Y**: Update all outdated apps
- **L / R**: Toggle release notes / details view
- **+**: Exit to Homebrew Menu

---

## How Version Comparison Works

1. Reads the `NRO0` header at offset `0x18` to locate the trailing `ASET` section, then reads `NACP` `display_version` (offset `0x3060`).
2. Normalizes leading `v` prefixes and platform suffixes (e.g., `v0.2.6` vs `0.2.6`, `v1.6.2-ns2` vs `1.6.2`).
3. Compares the normalized local version against the GitHub release `tag_name`, and persists the last installed tag in `sdmc:/config/kaiupdater/state.json` for repos whose NACP version doesn't match the release tag.

---

## Limitations & Notes

- **GitHub API Rate Limit**: Unauthenticated requests to `api.github.com` are limited to 60 requests/hour per IP. An optional `github_token` field in `sdmc:/config/kaiupdater/config.json` can raise this limit.
- **kaiHEN Core Files**: Updating ordinary `.nro` homebrew is supported. Updating core runtime binaries (`kaihen/bin/ro/main`, `hen/main`, `game/main`, `kaihen/lib/*.so`) is intentionally out of scope—update kaiHEN from a PC and reboot the console when upgrading kaiHEN itself.
- **Dynamic NRO Dependencies**: Built with `libounce` + `libcurl` + `libarchive`; if built dynamically, ensure `sdmc:/kaihen/lib/` has the matching shared libraries.
