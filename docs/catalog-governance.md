# Catalog governance

This is the C1 specification for C2-C12, not a description of shipped v0.1.0 behavior.

## Source review and publication

Track A discovers candidate sources and proposes changes to `catalog/sources.json` and `catalog/overrides.json` through pull requests. Human review is required. A Source Registry entry identifies a repository by immutable `github_repo_id` and current `owner/repo`; renames do not change its identity. A Package Override supplies reviewed asset selection, channel, and destination details when defaults are insufficient. Overrides cannot waive eligibility or Protected Path rules.

Track B refreshes release metadata incrementally about every six hours and publishes static `v1/catalog.json`; it cannot add unreviewed sources. Reject kaiHEN runtime, hbmenu, hbloader, system shared libraries and modules, background plugins including `*.nso` and `ftpd-plugin`, and exploit or bootstrap payloads including `bootstrap.bin`, whether from the catalog, a custom repository, Add App, or recovery.

## Catalog v1

The document has `schema_version`, `generated_at`, and `packages[]`. The v1 catalog carries an empty `kaihen.releases` array so previously deployed clients can still refresh. Each package record identifies `package_id`, `github_repo_id`, `repo_slug`, display metadata and channel, release and asset identifiers, artifact URL, size and SHA-256, extracted NACP version, target information, and `last_verified_at`. Single-NRO ZIP records additionally identify the exact member, extracted size and SHA-256. The schema and URL rules must validate the entire document before publication or client replacement. Release notes and historical assets do not belong in the catalog; fetch notes on user request.

The registry and override formats are defined and validated in C2 (#14). Community members can request additions through `.github/ISSUE_TEMPLATE/add-homebrew.yml` or open a pull request updating `catalog/sources.json` and `catalog/overrides.json`. Contributors propose source identity (`package_id`, `repo_slug`, immutable `github_repo_id`, `canonical_repo_url`) and any necessary override (`asset_glob`, `channel`, `install_type`, `zip_nro_member`, `default_target_rel`), explain eligibility and asset selection, and wait for maintainer review. Repeated Track A discovery runs reconcile open `automation/catalog-discovery` pull requests against `main` so human edits to `catalog/sources.json` and rejections or overrides in `catalog/overrides.json` are preserved across scheduled runs. Automation must not silently approve a source or broaden its destination permissions.

A reviewed source can have a `manual_update` override with a short single-line `reason` and explicit `targets` under `switch/`. Track B emits the repository ID, slug, reason and paths in the optional `manual_updates` array without creating an installable package record. The client displays the reason on matching local entries and skips installation from the reviewed repository or paths. Readers built before this field reject snapshots that include it. Ship a compatible reader before publishing the first record.

## Inspection and failure handling

C3-C5 build `make nro-inspect`, the single authoritative C++ NRO parser CLI, and invoke it from a Python standard-library generator. Batch GitHub GraphQL queries and automatically fall back to REST. Download and hash artifacts, validate NRO metadata and compare available upstream digests against actual bytes. On a partial failure retain the last verified package record without advancing `last_verified_at`; never turn failure into fresh metadata. Guard workflow concurrency so overlapping runs cannot publish older output over newer output.

## Client and trust

C6 selects online-refreshed, cached SD, then embedded `bin2s` snapshots. Conditional HTTPS requests use `ETag`, and the final response's `Date` from either 200 or 304 establishes `server_now`. A valid older catalog can supply the clock sample while the active snapshot and its cache metadata are retained. Automatic batch updates require both catalog `generated_at` and each package `last_verified_at` to be no more than 72 hours old relative to that clock. If freshness cannot be established, disable automatic batch updates; repeated failures do not extend it. Refresh roughly every six hours.

V1 relies on a fixed official HTTPS origin, strict TLS, schema and URL validation, local artifact SHA-256, and recoverable transactions. These do not independently protect against compromise of the catalog publisher's repository or Pages site. Detached Ed25519 signing is not a v1 blocker unless a low-overhead solution without custom cryptography fits cleanly.
