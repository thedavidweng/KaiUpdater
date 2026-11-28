# KaiUpdater

A lightweight, decentralized, GitHub-powered homebrew update manager for Nintendo Switch 2 running **kaiHEN** (`libounce`).

> [!IMPORTANT]
> **Current Implementation Status (`v0.1.0`):** Portable C++20 core, host test suite (`make host-test`), and Switch 2 release NRO (`make docker-build`) are implemented and verified in CI/container builds. **Physical Nintendo Switch 2 hardware testing (`Gate G1` / `Gate G2`, Issue `#7`) has not yet been executed** ([`docs/device-acceptance.md`](docs/device-acceptance.md)).

---

## Product Direction

KaiUpdater is a decentralized homebrew update manager — **not** an alternative homebrew launcher, centralized app store, firmware updater, or background daemon.

- Works directly with upstream **GitHub Releases** (`api.github.com`) without requiring developers to adopt a proprietary package format or register with a centralized index.
- Keeps user configuration in a single transparent JSON file (`sdmc:/config/kaiupdater/repos.json`).
- Separates a deterministic, host-testable C++20 core from Switch 2 platform services and the controller-native UI.

---

## Architecture

```
+-------------------------------------------------------------------+
|  Switch 2 UI & Platform Layer (src/platform/, src/ui/)            |
|  - libounce linear Framebuffer + switch-freetype + pl:u fonts     |
|  - switch-libjpeg-turbo (embedded NRO icon decode)                |
|  - pad + touch + applet hooks (dock/undock, focus, exit lock)     |
|  - Worker thread (non-blocking HTTP/FS) + switch-curl (Horizon    |
|    ssl TLS verification) + socket + nifm                          |
+---------------------------------+---------------------------------+
                                  | Narrow abstract interfaces
                                  v (include/kaiupdater/platform_*.hpp)
+-------------------------------------------------------------------+
|  Portable C++20 Core (src/core/, include/kaiupdater/)             |
|  - NroParser: NRO0 / MOD0 / OUN0 / ASET / NACP display_version    |
|  - VersionResolver: SemVer + prefix/suffix norm + downgrade guard |
|  - RepoConfig & AppState: yyjson repos.json / config.json / state |
|  - GitHubClient: Releases API, ETag/Last-Modified cache, rate-    |
|    limit budget, bounded streaming downloads, SHA256SUMS/digest   |
|  - TransactionManager: Staging, validation, backup, journal,      |
|    commit, rollback, startup recovery, Protected Path guard       |
+-------------------------------------------------------------------+
```

Key architectural decisions are recorded in [`docs/adr/`](docs/adr/):
- [`ADR 0001`](docs/adr/0001-renderer-and-ui-stack.md) — `libounce` Linear `Framebuffer` + `switch-freetype` + `libjpeg-turbo`
- [`ADR 0002`](docs/adr/0002-dependencies-networking-json-crypto.md) — C++20, `switch-curl` (Horizon `ssl`), `yyjson`, Portable SHA-256, and Deferred `libarchive`
- [`ADR 0003`](docs/adr/0003-version-inventory-and-state-model.md) — NACP + State Version Resolution & Ambiguity/Downgrade Policy
- [`ADR 0004`](docs/adr/0004-safe-transaction-and-self-update-policy.md) — Staging, Transaction Journal, Protected Paths, and Self-Update Boundary

---

## Configuration & On-Disk Layout

All KaiUpdater files on the console live under `sdmc:/config/kaiupdater/`:

| File | Purpose |
|---|---|
| `sdmc:/config/kaiupdater/repos.json` | Single source of truth for configured repositories |
| `sdmc:/config/kaiupdater/config.json` | Optional settings (e.g., `github_token` to raise API quota from 60 to 5,000 req/hr) |
| `sdmc:/config/kaiupdater/state.json` | `Installation Record` store (`release_id`, `release_tag`, `asset_id`, `installed_paths`, `installed_sha256`) |
| `sdmc:/config/kaiupdater/cache.json` | Conditional request cache (`ETag`, `Last-Modified`, cached release summary, rate-limit reset) |
| `sdmc:/config/kaiupdater/tmp/journal.json` | Active `Transaction Journal` (`schema_version = 2`) for write-ahead crash recovery on startup |
| `sdmc:/config/kaiupdater/tmp/` | Isolated `Staging Area`, transient backups (`*.bak`), and transaction journal |

### `repos.json` Schema (`v0.1.0`)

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
| `name` | Yes | Display name shown in the UI. |
| `repo` | Yes | GitHub repository in `owner/repo` format. |
| `asset` | Yes | Exact asset filename or glob (`*`, `?`) matched case-sensitively against release assets. |
| `type` | No | `nro` (default in `v0.1.0`) or `zip` (enabled in `v0.2.0`). |
| `target` | When `type=nro` | Destination `.nro` path (`sdmc:/switch/...`). |
| `extract_to` | When `type=zip` (`v0.2.0`) | Authorized root directory for validated ZIP extraction. |
| `version_nro` | When `type=zip` (`v0.2.0`) | `.nro` path used for local `NACP` version inspection. |
| `prerelease` | No | `true` to consider non-draft prereleases via `/releases`; default `false` (`/releases/latest`). |
| `sha256_asset` | No | Optional checksum manifest asset name (e.g., `SHA256SUMS`) used alongside GitHub asset `digest`. |

---

## Update Correctness & Safety Guarantees

1. **Local Version Detection & Record Invalidation**:
   - Inspects `NRO0` -> `ASET` -> `NACP` `display_version` (`0x3060`) and `MOD0`/`OUN0` platform metadata (`Switch2` vs `Switch1`/unknown).
   - Cross-checks on-disk file SHA-256 against `state.json`; if modified externally, the stale `Installation Record` is invalidated and `NACP` version takes precedence.
2. **Explicit Version & Asset Semantics**:
   - Compares normalized SemVer (`v` prefix and known platform suffixes stripped only for ordering) plus release/asset ID and digest change detection (`AssetChanged`).
   - Never silently picks among multiple matching assets (`AmbiguousAsset`), never silently ignores a missing configured `sha256_asset` (`MissingChecksumManifest`), never silently downgrades (`LocalNewer`), and excludes unverified assets from unattended batch updates (`Y`).
3. **Verified Network & Checksums**:
   - Enforces HTTPS TLS verification (`CURLOPT_SSL_VERIFYPEER=1`, `CURLOPT_SSL_VERIFYHOST=2`), `CURLOPT_UNRESTRICTED_AUTH=0`, bounded request sizes, streaming downloads, cancellation, `ETag`/`If-None-Match`, and `Retry-After` / secondary rate-limit cooldowns.
   - Verifies SHA-256 against GitHub API `asset.digest` (`sha256:...`) and/or `sha256_asset` checksum manifests (`SHA256SUMS`).
4. **Recoverable Write-Ahead File Transactions**:
   - Checks SD free storage -> downloads to `tmp/` -> verifies size, SHA-256, and Switch 2 `NRO0`/`MOD0`/`OUN0`/`ASET` -> revalidates target hash -> writes `Prepared` journal -> backs up existing `.nro` -> writes `Promoting` journal -> swaps staged file (`fsdev_rename`-safe `.prev` preservation) -> writes `Promoted` journal -> commits `state.json` -> writes `Committed` journal -> removes backup & journal.
   - Startup recovery inspects `tmp/journal.json` idempotently, preserves corrupt/unsupported journals for inspection, and blocks new writes while unresolved (`recovery_required`). Process-crash recovery is distinct from hardware power-loss durability on FAT32/exFAT (`sdmc:`), which is not claimed without device evidence.
5. **Non-Modification Boundaries**:
   - Restricts `v0.1.0` single-NRO writes to normalized `sdmc:/switch/*.nro` paths (`UnauthorizedTarget`), and refuses writes to `sdmc:/kaihen/`, shared libraries, system partitions, `sdmc:/hbmenu.nro`, or the running `KaiUpdater.nro` binary (self-update remains disabled until `v1.0.0` hardware validation).

---

## Controls (`hbmenu`-aligned)

| Input | Action |
|---|---|
| **D-Pad / Left Stick** | Navigate application list / scroll release notes |
| **A** | Update selected app (with confirmation if `LocalNewer`/`UnknownVersion`) |
| **X** | Check all repositories for updates |
| **Y** | Batch-update all eligible outdated apps |
| **L / R** | Toggle release notes / details pane |
| **B** | Cancel active operation / close modal / back |
| **Plus (`+`)** | Exit cleanly to `hbmenu` |
| **Touch** *(Handheld)* | Tap row/button, drag to scroll |

---

## Milestones

- **`v0.1.0`**: Pinned `[ounce]` toolchain, portable core, `NRO0`/`OUN0`/`NACP` parser, `repos.json`/`config.json`/`state.json`, GitHub Releases client with ETag & rate-limit awareness, verified downloads, recoverable single-NRO & batch updates, controller-native UI, and reproducible release packaging.
- **`v0.2.0`**: Secure `libarchive` ZIP package installation (explicit path allowlist, traversal/symlink rejection), file ownership manifests, user-data preservation, on-device repository management (`swkbd`), and installed-application binding.
- **`v1.0.0`**: Hardware-verified self-update, release channels, version pinning, recovery hardening, complete documentation, and physical Switch 2 acceptance sign-off.

---

## Building & Testing

```sh
# Deterministic host unit tests (macOS or Linux, C++20, no Docker required)
make host-test

# Host sanitizer suite (ASan/UBSan + ThreadSanitizer) & SHA-256 OpenSSL/hashlib parity check
make host-test-sanitizers && python3 tests/verify_sha256.py

# Reproducible Switch 2 Release NRO + artifact audit in pinned Docker container
make docker-build

# Package release assets (KaiUpdater.nro, KaiUpdater-vX.Y.Z-sd.zip, BUILDINFO.json, SHA256SUMS)
make release
```

See [`AGENTS.md`](AGENTS.md), [`UPSTREAM.json`](UPSTREAM.json), [`GLOSSARY.md`](GLOSSARY.md), and [`docs/device-acceptance.md`](docs/device-acceptance.md) for engineering rules, pinned dependencies, and hardware verification gates.

## License

Licensed under the MIT License ([`LICENSE`](LICENSE)). Third-party dependency notices and license texts are in [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and [`LICENSES/`](LICENSES/).
