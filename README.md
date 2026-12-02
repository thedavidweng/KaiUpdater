<p align="center">
  <img src="docs/images/icon.png" width="112" alt="KaiUpdater" />
</p>

# KaiUpdater

KaiUpdater is a native homebrew update manager for Switch 2 consoles running kaiHEN. On first launch it finds `.nro` files already installed under `sdmc:/switch/` and matches them to a reviewed static catalog, with no JSON to write by hand. The catalog at `https://thedavidweng.github.io/KaiUpdater/v1/catalog.json` refreshes over HTTPS; an embedded copy of `catalog/v1/catalog.json` is the offline baseline when the network or the cache is unavailable.

You can add an uncataloged GitHub app on the console with `swkbd`, confirm or switch a fork before the first install, and restore the upstream source later. Downloads are SHA-256 checked and applied through a recoverable file transaction. Catalog Single-NRO ZIPs (Contract 1) are extracted to the one declared `.nro` and then take the same path. kaiHEN runtime status and `system.json` shared-library verification are read only; KaiUpdater never writes kaiHEN, `hbmenu`, plugins, or system files, and it does not update itself.

The project is still experimental. Host C++ and Python suites, ASan/UBSan/TSan, `nro-inspect`, and the reproducible Docker Switch 2 `libounce` build plus artifact audit pass. Initial physical Switch 2 testing on firmware `23.0.1` verified launch/discovery, direct `.nro` update, and Contract 1 Single-NRO `.zip` extraction; remaining console acceptance items are tracked in [`docs/device-acceptance.md`](docs/device-acceptance.md). Contract 2 Managed-Resource ZIP (`#9`) and self-update (`#11`) are deferred Post-v1.

## Screenshots

| App List (Dark) | Update Confirmation (Dark) | Release Notes (Light) |
|---|---|---|
| ![App list in dark theme](docs/images/list-dark.png) | ![Update confirmation in dark theme](docs/images/confirm-dark.png) | ![Release notes in light theme](docs/images/notes-light.png) |

Screenshots are rendered on a Mac by the app's own Framebuffer renderer and controller, using sample apps, versions, and the bundled Noto Sans font. On the console, KaiUpdater uses the system shared font and follows the system Basic Black / Basic White theme.

## Features

- **Single `hbmenu` entry:** Installs as one standalone Switch 2 NRO (`switch/kaiupdater/kaiupdater.nro`).
- **Zero-setup catalog:** Discovers local homebrew and checks the reviewed catalog before any custom source. Direct GitHub API calls are reserved for custom repositories, Add App, and Release Notes you open.
- **Local version detection:** Reads the installed version from each `.nro`'s `NACP` and checks Switch 2 `OUN0` metadata. Files changed outside KaiUpdater are detected by SHA-256 and re-read.
- **Fork-safe sources:** Ambiguous catalog matches stay out of batch updates until you confirm the repository, channel, and target. Bindings stay with the installed path when you switch forks.
- **Verified downloads:** TLS certificate verification is always on. Assets are checked against GitHub's SHA-256 `digest`, catalog SHA-256, and an optional `SHA256SUMS` manifest before install.
- **Recoverable installs:** Downloads are staged, validated, backed up, and swapped under a write-ahead journal. An interrupted install is rolled back on the next launch.
- **Careful batch updates:** `Y` only updates verified apps with a newer release whose catalog and package metadata are inside the 72-hour freshness window. Downgrades, unknown versions, ambiguous assets, unconfirmed sources, and unverified assets always need individual confirmation.
- **Rate-limit aware:** Conditional requests (`ETag`) keep catalog and release re-checks cheap, and the sidebar shows the remaining GitHub API quota.

## Requirements

- Nintendo Switch 2 with kaiHEN (initial hardware checks verified on firmware `23.0.1`; full acceptance in progress)
- An internet connection for catalog refresh and downloads; the embedded catalog still works offline

## Installation

1. Download `KaiUpdater-v<version>-sd.zip` from [GitHub Releases](../../releases) and extract it to the root of your SD card (so `sdmc:/switch/kaiupdater/kaiupdater.nro` is in place), or copy `kaiupdater.nro` there directly. To build from source instead, run `make docker-build` and copy `dist/sd/switch/kaiupdater/kaiupdater.nro`.
2. Start kaiHEN, open `hbmenu`, and launch KaiUpdater. It creates `sdmc:/config/kaiupdater/` as it needs files. You do not write those files yourself.
3. If an older `sdmc:/config/kaiupdater/repos.json` is present, the first launch copies every entry into `custom_repos.json` and `bindings.json` and leaves `repos.json` in place. `config.json` remains optional.

To uninstall, delete `sdmc:/switch/kaiupdater/` (or legacy `sdmc:/switch/KaiUpdater/`) and `sdmc:/config/kaiupdater/` from your SD card. Apps installed through KaiUpdater stay where they are.

## SD card layout

| Path | Role |
|---|---|
| `sdmc:/switch/kaiupdater/kaiupdater.nro` | The app `hbmenu` launches. |
| `sdmc:/config/kaiupdater/` | Bindings, custom sources, install state, catalog cache, and transaction files. Created automatically. |

`repos.json` is optional legacy input. See [`docs/configuration.md`](docs/configuration.md) for each managed file, `config.json`, and what `Minus` can change on the console.

## Controls

| Input | Action |
|---|---|
| **D-pad / Left Stick Up & Down** | Move focus, scroll a dialog, or browse ambiguous sources |
| **A** | Confirm the focused app: Update, Install, Confirm Source, Reinstall Latest, or open Release Notes when it is already current |
| **B** | Back / cancel a check, download, or dialog |
| **X** | Refresh the catalog and check custom sources |
| **Y** | Batch-update verified apps with a fresh newer release |
| **L / R** | Switch filter tabs: All, Updates, Up to date, Unidentified |
| **Minus (`-`)** | Manage Sources & Diagnostics: Add App from GitHub URL, Bind / Switch Source, Restore Upstream Source, Switch Channel, Select Release Asset, Update Manually / Resume KaiUpdater Updates, Unbind / Remove Custom Source, View Release Notes, kaiHEN System Diagnostics (Read-Only) |
| **Plus (`+`)** | Exit to `hbmenu` |
| **Touch** *(Handheld)* | Tap a row or filter tab; tap again to open; tap dialog buttons |

- **Confirmation first:** Every install opens a dialog with the source, target path, release, asset, and verification method. Overwriting a newer or unknown local version, replacing a switched source, and reinstalling the same NACP version default to **Cancel**.
- **Protected paths:** Writes to `sdmc:/kaihen/`, `sdmc:/hbmenu.nro`, the running `kaiupdater.nro` (regardless of filename case), and anything outside `sdmc:/switch/*.nro` are refused.
- **Recovery lock:** If an earlier install was interrupted and cannot be resolved automatically, new installs stay blocked until the files under `sdmc:/config/kaiupdater/tmp/` are inspected.
- **Read-only kaiHEN:** View live status and IPC plugins through `libkaihen` and verify shared libraries against `sdmc:/kaihen/system.json`.
- **Risk notice:** Experimental homebrew carries platform and account risks with no claims of undetectability or ban safety.

## Requesting Catalog Additions

KaiUpdater's default catalog tracks reviewed open-source Switch 2 homebrew published on GitHub Releases as standalone `.nro` binaries or Contract 1 Single-NRO `.zip` archives.

- **Open an issue:** Use the [Request Homebrew for Catalog](../../issues/new?template=add-homebrew.yml) form with the upstream `https://github.com/<owner>/<repo>` URL and any Switch 2 asset selection notes.
- **Open a pull request:** Add the repository's `package_id`, `repo_slug`, immutable `github_repo_id`, and `canonical_repo_url` to [`catalog/sources.json`](catalog/sources.json) (plus an entry in [`catalog/overrides.json`](catalog/overrides.json) when `asset_glob`, `channel`, `single_nro_zip`, or `default_target_rel` is needed), then run `python3 -m tools.catalog.schema_validator --check-repo-files`.
- **Use on console immediately:** Any eligible GitHub repository can also be added directly on the console via `Minus` -> **Add App from GitHub URL** (`swkbd`) before it enters the shared catalog.

Protected components (`kaiHEN`, `hbmenu`, `hbloader`), background plugins, `.nso` modules, exploit payloads, and multi-file Contract 2 resource archives (`#9`) are not accepted into the v1 catalog; see [`docs/catalog-governance.md`](docs/catalog-governance.md).

## Building

Host tests run without Docker, and the Switch 2 NRO builds reproducibly via the pinned `Dockerfile` (`devkitpro/devkita64:20260219` + `[ounce]` `libounce`):

Native host tests require CMake and zlib development headers. The pinned libzip source ships with the repository and builds offline. See the [ZIP dependency evaluation](docs/zip-dependency-evaluation.md) for its build and update procedure.

```sh
make host-test             # Deterministic host unit tests
make nro-inspect           # Host NRO inspection CLI
make host-test-sanitizers  # ASan/UBSan + ThreadSanitizer runs
make docker-build          # Switch 2 Release NRO + artifact audit
make release               # Package dist/release/ assets and SHA256SUMS
```

See [`AGENTS.md`](AGENTS.md), [`UPSTREAM.json`](UPSTREAM.json), [`docs/compatibility-and-notes.md`](docs/compatibility-and-notes.md), and [`docs/adr/`](docs/adr/) for architecture, safety guarantees, and pinned dependencies.

## Credits & License

Licensed under the MIT License ([`LICENSE`](LICENSE)); third-party notices and bundled font licenses are in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

Thanks to the `ouncebrew` (`kaihen`, `libounce`, `ounce-devkit`, `ounce-hbmenu`, `ounce-hbloader`) community, and to [`KaiLocale`](https://github.com/thedavidweng/kailocale), which KaiUpdater shares its build setup and Horizon-styled interface with.
