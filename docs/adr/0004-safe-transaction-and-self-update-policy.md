# ADR 0004: Safe File Transactions, Protected Paths, and Self-Update Boundary

- **Status:** Accepted
- **Date:** 2026-11-27

## Context

Interrupting a direct write to an `.nro` on SD (`sdmc:/`) can leave a truncated or corrupted binary, and overwriting `kaiHEN`, `hbmenu.nro`, or the running `KaiUpdater.nro` can break homebrew boot or crash mid-execution.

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
2. **Authorized Destinations & Protected Paths:**
   - `v0.1.0` restricts single-NRO installations to normalized `sdmc:/switch/*.nro` paths (`is_authorized_v1_nro_target`) and hard-denies `sdmc:/kaihen/`, `sdmc:/atmosphere/`, `sdmc:/bootloader/`, `sdmc:/hbmenu.nro`, `sdmc:/switch/hbmenu.nro`, `sdmc:/config/kaiupdater/`, system partitions, and `self_nro_rel_path`.
3. **Self-Update Policy:**
   - Self-update is **disabled** in `v0.1.0` and `v0.2.0` (`Protected Path` rejection when targeting `KaiUpdater.nro`). It will be enabled only in `v1.0.0` after running-binary replacement behavior under `ounce-hbloader` is verified on physical Switch 2 hardware.

## Consequences

- We explicitly distinguish **process-crash recovery** (guaranteed by write-ahead journaling, `.prev` preservation, and backup retention until `state.json` commit) from **power-loss durability** on FAT32/exFAT (`sdmc:`): we do **not** claim filesystem rename atomicity or physical media power-loss durability without hardware evidence.
