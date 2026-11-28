<p align="center">
  <img src="docs/images/icon.png" width="112" alt="KaiUpdater" />
</p>

# KaiUpdater

KaiUpdater is a native homebrew update manager for Switch 2 consoles running kaiHEN. The v0.1.0 foundation reads apps from a JSON file, checks GitHub Releases, and installs `.nro` updates from a controller-first screen styled after Horizon System Settings. Its NRO/NACP parser, GitHub client, recoverable transaction installer, and UI are built and host-tested.

The C1-C12 roadmap evolves it into a zero-setup catalog-first homebrew update manager and NRO installer. Planned work includes an embedded and refreshed static catalog, five-level local discovery, fork-safe source confirmation, Add App, Single-NRO ZIP support, and read-only kaiHEN diagnostics. See [catalog governance](docs/catalog-governance.md) for the specification.

The project is still experimental. The core logic is covered by host tests and the Switch 2 NRO builds in a pinned container, but it has **not been tested on physical Switch 2 hardware yet** (see [`docs/device-acceptance.md`](docs/device-acceptance.md)). KaiUpdater only writes the `.nro` files you configure, never touches kaiHEN, `hbmenu`, or system files, and does not update itself.

## Screenshots

| App List (Dark) | Update Confirmation (Dark) | Release Notes (Light) |
|---|---|---|
| ![App list in dark theme](docs/images/list-dark.png) | ![Update confirmation in dark theme](docs/images/confirm-dark.png) | ![Release notes in light theme](docs/images/notes-light.png) |

Screenshots are rendered on a Mac by the app's own Framebuffer renderer and controller, using sample apps, versions, and the bundled Noto Sans font. On the console, KaiUpdater uses the system shared font and follows the system Basic Black / Basic White theme.

## Features

- **Single `hbmenu` entry:** Installs as one standalone Switch 2 NRO (`switch/KaiUpdater/KaiUpdater.nro`).
- **Current GitHub Releases configuration:** Each app is a `repo`, an `asset` name or glob, and a `target` path. The catalog is planned.
- **Local version detection:** Reads the installed version from each `.nro`'s `NACP` and checks Switch 2 `OUN0` metadata. Files changed outside KaiUpdater are detected by SHA-256 and re-read.
- **Verified downloads:** TLS certificate verification is always on. Assets are checked against GitHub's SHA-256 `digest` and an optional `SHA256SUMS` manifest before install.
- **Recoverable installs:** Downloads are staged, validated, backed up, and swapped under a write-ahead journal. An interrupted install is rolled back on the next launch.
- **Careful batch updates:** `Y` only updates verified apps with a newer release. Downgrades, unknown versions, ambiguous assets, and unverified assets always need individual confirmation.
- **Rate-limit aware:** Conditional requests (`ETag`) keep re-checks cheap, and the sidebar shows the remaining GitHub API quota.

## Requirements

- Nintendo Switch 2 with kaiHEN (hardware validation pending)
- An internet connection

## Installation

No release has been published yet. Until `v0.1.0` is released, build the NRO yourself (see [Building](#building)).

1. Run `make docker-build`, then copy `dist/sd/switch/KaiUpdater/KaiUpdater.nro` to `sdmc:/switch/KaiUpdater/KaiUpdater.nro` on your SD card.
2. Create `sdmc:/config/kaiupdater/repos.json` listing the apps to manage (example below).
3. Start kaiHEN, open `hbmenu`, and launch KaiUpdater.

To uninstall, delete `sdmc:/switch/KaiUpdater/` and `sdmc:/config/kaiupdater/` from your SD card. Apps installed through KaiUpdater stay where they are.

## Configuration

```json
{
  "apps": [
    {
      "name": "KaiLocale",
      "repo": "thedavidweng/kailocale",
      "asset": "KaiLocale.nro",
      "target": "sdmc:/switch/KaiLocale/KaiLocale.nro",
      "sha256_asset": "SHA256SUMS"
    }
  ]
}
```

`target` must be a `.nro` under `sdmc:/switch/`. An optional `sdmc:/config/kaiupdater/config.json` can hold a `github_token` to raise the API quota from 60 to 5,000 requests per hour. See [`docs/configuration.md`](docs/configuration.md) for every field and the files KaiUpdater keeps on the SD card.

## Controls & Behavior

| Input | Action |
|---|---|
| **D-pad / Left Stick Up & Down** | Move focus / scroll release notes |
| **A** | Update, install, or show details for the focused app |
| **X** | Check all apps for updates |
| **Y** | Update all verified apps with a newer release |
| **L / R** | Show release notes |
| **B** | Cancel the current check or download / close a dialog |
| **Plus (`+`)** | Exit to `hbmenu` |
| **Touch** *(Handheld)* | Tap to focus, tap again to open; tap dialog buttons |

- **Confirmation first:** Every install opens a dialog with the target path, release, asset, and verification method. Overwriting a newer or unknown local version defaults to **Cancel**.
- **Protected paths:** Writes to `sdmc:/kaihen/`, `sdmc:/hbmenu.nro`, the running `KaiUpdater.nro`, and anything outside `sdmc:/switch/*.nro` are refused.
- **Recovery lock:** If an earlier install was interrupted and cannot be resolved automatically, new installs stay blocked until the files under `sdmc:/config/kaiupdater/tmp/` are inspected.
- **Risk notice:** Experimental homebrew carries platform and account risks with no claims of undetectability or ban safety.

## Building

Host tests run without Docker, and the Switch 2 NRO builds reproducibly via the pinned `Dockerfile` (`devkitpro/devkita64:20260219` + `[ounce]` `libounce`):

```sh
make host-test             # Deterministic host unit tests
make host-test-sanitizers  # ASan/UBSan + ThreadSanitizer runs
make docker-build          # Switch 2 Release NRO + artifact audit
make release               # Package dist/release/ assets and SHA256SUMS
```

See [`AGENTS.md`](AGENTS.md), [`UPSTREAM.json`](UPSTREAM.json), [`docs/compatibility-and-notes.md`](docs/compatibility-and-notes.md), and [`docs/adr/`](docs/adr/) for architecture, safety guarantees, and pinned dependencies.

## Credits & License

Licensed under the MIT License ([`LICENSE`](LICENSE)); third-party notices and bundled font licenses are in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

Thanks to the `ouncebrew` (`kaihen`, `libounce`, `ounce-devkit`, `ounce-hbmenu`, `ounce-hbloader`) community, and to [`KaiLocale`](https://github.com/thedavidweng/kailocale), which KaiUpdater shares its build setup and Horizon-styled interface with.
