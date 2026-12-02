# ADR 0004: Safe File Transactions, Protected Paths, and Self-Update Boundary

- **Status:** Accepted
- **Date:** 2026-11-27
- **Updated:** 2026-11-28

## Context

Interrupting a direct write to an `.nro` on SD (`sdmc:/`) can leave a truncated or corrupted binary, and overwriting `kaiHEN`, `hbmenu.nro`, or the running `kaiupdater.nro` can break homebrew boot or crash mid-execution.

## Decision

1. **Write-Ahead Transaction Protocol & Staging (`v0.1.0` single-NRO):**
   - Check SD free space via `available_storage_bytes()` (`std::filesystem::space` / `libounce` `fsdev_statvfs`) before download and before commit.
   - Download into `sdmc:/config/kaiupdater/tmp/tx_<hash16>_stage.part` using `fflush`/`fsync`/`fclose`.
   - Validate byte length, SHA-256 (`asset.digest` and/or mandatory `sha256_asset` manifest when configured; disclose assets without cryptographic verification and exclude them from unattended batch updates), and valid Switch 2 `NRO0`/`MOD0`/`OUN0 (platform == 2)`/`ASET` structure.
   - Revalidate existing target hash immediately before backup so external changes (e.g., FTP) are never silently overwritten.
   - Execute write-ahead phases in `sdmc:/config/kaiupdater/journal.json` (`schema_version = 2`):
     1. Persist `Prepared` journal before touching target.
     2. Move existing target to `tx_<tx_id>_backup.bak` using non-destructive `.prev` preservation (`fsdev_rename` refuses overwrite).
     3. Persist `Promoting` journal, promote stage -> target, verify target SHA-256.
     4. Persist `Promoted` journal, write `state.json`, persist `Committed` journal.
     5. Only after `state.json` + `Committed` succeed, remove backup, stage, and journal. A failed cleanup keeps the `Committed` journal so the next launch can finish it.
   - `journal.json` and `state.json` use the same replace commit point: the rename of `<file>.tmp` onto the primary name. A crash after the primary is parked at `<file>.prev` restores that predecessor and discards the uncommitted `.tmp`. A lone `.tmp` is unresolved metadata and is not promoted. Recovery deletes `.prev` / `.tmp` before the primary so an older predecessor cannot be resurrected. Corrupt or unmatched metadata is preserved.
   - Startup recovery is idempotent. `CorruptJournalPreserved` / `Failed` leaves evidence on disk and blocks new installations (`recovery_required = true`). While that flag is set, inventory invalidations are not written back to `state.json`. A target whose hash matches neither the original nor the staged binary is left in place and reported as a recovery conflict. Staging and backup paths in the journal must be exactly `tx_<tx_id>_stage.part` and `tx_<tx_id>_backup.bak`.
   - The baseline can be followed as ten steps: (1) check free space, (2) stage download, (3) verify size, hash and format, (4) revalidate target and free space, (5) persist `Prepared`, (6) back up target, (7) persist `Promoting` and promote stage, (8) verify target and persist `Promoted`, (9) commit state and persist `Committed`, and (10) clean up only after commit. Failed cleanup retains the journal.
2. **Authorized Destinations & Protected Paths:**
   - `v0.1.0` restricts single-NRO installations to normalized `sdmc:/switch/*.nro` paths (`is_authorized_v1_nro_target`) and hard-denies `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/hbmenu.nro`, `sdmc:/switch/hbmenu.nro`, `sdmc:/config/kaiupdater/`, system partitions, and `self_nro_rel_path`.
3. **Self-Update Policy:**
   - Self-update remains deferred post-v1 (#11), until running-binary replacement under `ounce-hbloader` is verified on physical Switch 2 hardware. It is never combined with kaiHEN or system updates.

## Planned ZIP contracts and eligibility

Both contracts route through `TransactionInstaller`. The libzip reader enumerates entries and streams data. KaiUpdater validates the archive against the applicable installation contract and controls all staging paths.

- **Contract 1, Single-NRO ZIP (C9, #8, v1 scope):** The catalog specifies archive URL, size and SHA-256, exact NRO member path, extracted NRO size and SHA-256, and validated NACP and `OUN0`. Stage the archive and verify its hash; validate all entries, rejecting absolute paths, `..`, invalid UTF-8, duplicate or case-insensitive collisions, symlinks, special files, encryption, excessive entry count or uncompressed size, and Protected Paths. Extract only the declared member, verify its size, SHA-256, `NRO0`, `OUN0`, and `ASET`, then commit through the standard NRO transaction.
- **Contract 2, Managed-Resource ZIP (C11, #9, deferred post-v1):** A reviewed Package Override must declare approved subtrees, destination mappings, required resources, user-data and config exclusions, file ownership manifests, cross-package conflict rejection, and obsolete-file cleanup. Never extract arbitrary archives onto the SD root.

Apply eligibility and Protected-Component rules uniformly to catalog entries, custom repositories, Add App, and recovery entry points. Exclude kaiHEN runtime, hbmenu, hbloader, system shared libraries and modules, background plugins (`*.nso`, `ftpd-plugin`), and bootstrap or exploit payloads including `bootstrap.bin`.

## Consequences

- We explicitly distinguish **process-crash recovery** (guaranteed by write-ahead journaling, `.prev` preservation, and backup retention until `state.json` commit) from **power-loss durability** on FAT32/exFAT (`sdmc:`): we do **not** claim filesystem rename atomicity or physical media power-loss durability without hardware evidence.
