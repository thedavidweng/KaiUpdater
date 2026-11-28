#include "kaiupdater/installer.hpp"

#include <cctype>
#include <cstdio>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

namespace kaiupdater {

namespace {

constexpr std::uint32_t kJournalSchemaVersion = 2;
constexpr std::uint64_t kStorageMarginBytes = 512u * 1024u; // 512 KiB headroom for metadata/FAT

const char* phase_to_str(JournalPhase p) {
    switch (p) {
    case JournalPhase::Prepared: return "prepared";
    case JournalPhase::Promoting: return "promoting";
    case JournalPhase::Promoted: return "promoted";
    case JournalPhase::Committed: return "committed";
    }
    return "prepared";
}

bool parse_phase_strict(std::string_view s, JournalPhase& out) {
    if (s == "prepared") {
        out = JournalPhase::Prepared;
        return true;
    }
    if (s == "promoting") {
        out = JournalPhase::Promoting;
        return true;
    }
    if (s == "promoted") {
        out = JournalPhase::Promoted;
        return true;
    }
    if (s == "committed") {
        out = JournalPhase::Committed;
        return true;
    }
    return false;
}

bool is_valid_tx_id(std::string_view id) {
    if (id.size() < 8 || id.size() > 64) {
        return false;
    }
    for (const char ch : id) {
        if (!std::isxdigit(static_cast<unsigned char>(ch)) && ch != '_' && ch != '-') {
            return false;
        }
    }
    return true;
}

bool is_valid_tmp_rel_path(std::string_view raw) {
    if (raw.empty()) {
        return false;
    }
    const auto norm = normalize_sdmc_relative_path(raw);
    if (!norm.has_value()) {
        return false;
    }
    constexpr std::string_view kPrefix = "config/kaiupdater/tmp/";
    return norm->size() > kPrefix.size() && norm->compare(0, kPrefix.size(), kPrefix) == 0;
}

bool write_journal(const std::filesystem::path& jpath,
                   const TransactionJournal& j,
                   std::string& out_error,
                   const FsFaultHook& fault_hook = nullptr) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (!doc) {
        out_error = "OOM allocating journal";
        return false;
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_uint(doc, root, "schema_version", j.schema_version);
    yyjson_mut_obj_add_strcpy(doc, root, "tx_id", j.tx_id.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "phase", phase_to_str(j.phase));
    yyjson_mut_obj_add_strcpy(doc, root, "repo_id", j.repo_id.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "repo", j.repo.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "target_rel", j.target_rel.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "staged_rel", j.staged_rel.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "backup_rel", j.backup_rel.c_str());
    yyjson_mut_obj_add_bool(doc, root, "original_existed", j.original_existed);
    yyjson_mut_obj_add_strcpy(doc, root, "original_sha256", j.original_sha256.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "staged_sha256", j.staged_sha256.c_str());
    yyjson_mut_obj_add_uint(doc, root, "staged_size", j.staged_size);
    yyjson_mut_obj_add_uint(doc, root, "release_id", j.release_id);
    yyjson_mut_obj_add_strcpy(doc, root, "release_tag", j.release_tag.c_str());
    yyjson_mut_obj_add_uint(doc, root, "asset_id", j.asset_id);
    yyjson_mut_obj_add_strcpy(doc, root, "asset_name", j.asset_name.c_str());
    yyjson_mut_obj_add_uint(doc, root, "installed_at", j.installed_at);

    std::size_t len = 0;
    char* json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &len);
    yyjson_mut_doc_free(doc);
    if (!json) {
        out_error = "Failed serializing journal.json";
        return false;
    }
    const bool ok = write_file_atomic(jpath, std::string_view(json, len), out_error, fault_hook);
    std::free(json);
    return ok;
}

bool read_journal_strict(const std::filesystem::path& jpath,
                         std::string_view self_nro_rel_path,
                         TransactionJournal& out,
                         std::string& out_error) {
    std::string text;
    if (!read_file_bounded(jpath, 256u * 1024u, text, out_error)) {
        return false;
    }

    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(text.data(), text.size(), 0, nullptr, &err);
    if (!doc) {
        out_error = std::string("Corrupt journal.json: ") + (err.msg ? err.msg : "parse error");
        return false;
    }

    yyjson_val* root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        out_error = "Corrupt journal.json: root is not an object";
        return false;
    }

    yyjson_val* sv = yyjson_obj_get(root, "schema_version");
    if (!sv || !yyjson_is_uint(sv) || yyjson_get_uint(sv) != kJournalSchemaVersion) {
        yyjson_doc_free(doc);
        out_error = "Unsupported or missing journal schema_version";
        return false;
    }
    out.schema_version = kJournalSchemaVersion;

    auto get_s = [root](const char* k) -> std::string {
        yyjson_val* v = yyjson_obj_get(root, k);
        return (v && yyjson_is_str(v)) ? std::string(yyjson_get_str(v), yyjson_get_len(v)) : std::string{};
    };
    auto get_u = [root](const char* k) -> std::uint64_t {
        yyjson_val* v = yyjson_obj_get(root, k);
        return (v && yyjson_is_uint(v)) ? yyjson_get_uint(v) : 0;
    };

    const std::string phase_s = get_s("phase");
    if (!parse_phase_strict(phase_s, out.phase)) {
        yyjson_doc_free(doc);
        out_error = "Unsupported journal phase: " + phase_s;
        return false;
    }

    out.tx_id = get_s("tx_id");
    out.repo_id = get_s("repo_id");
    out.repo = get_s("repo");
    out.target_rel = get_s("target_rel");
    out.staged_rel = get_s("staged_rel");
    out.backup_rel = get_s("backup_rel");
    yyjson_val* orig_v = yyjson_obj_get(root, "original_existed");
    if (!orig_v || !yyjson_is_bool(orig_v)) {
        yyjson_doc_free(doc);
        out_error = "Journal missing boolean original_existed";
        return false;
    }
    out.original_existed = yyjson_get_bool(orig_v);
    out.original_sha256 = get_s("original_sha256");
    out.staged_sha256 = get_s("staged_sha256");
    out.staged_size = get_u("staged_size");
    out.release_id = get_u("release_id");
    out.release_tag = get_s("release_tag");
    out.asset_id = get_u("asset_id");
    out.asset_name = get_s("asset_name");
    out.installed_at = get_u("installed_at");
    yyjson_doc_free(doc);

    if (!is_valid_tx_id(out.tx_id)) {
        out_error = "Journal contains invalid tx_id";
        return false;
    }
    if (!is_authorized_v1_nro_target(out.target_rel, self_nro_rel_path)) {
        out_error = "Journal target_rel is unauthorized or protected: " + out.target_rel;
        return false;
    }
    if (!is_valid_tmp_rel_path(out.staged_rel)) {
        out_error = "Journal staged_rel escapes staging directory";
        return false;
    }
    if (out.original_existed && !is_valid_tmp_rel_path(out.backup_rel)) {
        out_error = "Journal backup_rel escapes staging directory";
        return false;
    }
    if (!normalize_sha256_hex(out.staged_sha256).has_value()) {
        out_error = "Journal staged_sha256 invalid";
        return false;
    }
    if (out.original_existed && !normalize_sha256_hex(out.original_sha256).has_value()) {
        out_error = "Journal original_sha256 invalid";
        return false;
    }
    return true;
}

bool file_matches_sha256(const std::filesystem::path& path, const std::string& expected_hex) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || expected_hex.empty()) {
        return false;
    }
    std::string actual;
    std::string err;
    return sha256_file(path, actual, err) && actual == expected_hex;
}

bool persist_state_record(const TransactionJournal& j,
                          InstallStateStore* state,
                          const std::filesystem::path* state_path,
                          std::string& out_error) {
    if (!state || !state_path) {
        return true;
    }
    InstallationRecord rec;
    rec.repo_id = j.repo_id;
    rec.repo = j.repo;
    rec.target_path = j.target_rel;
    rec.release_id = j.release_id;
    rec.release_tag = j.release_tag;
    rec.asset_id = j.asset_id;
    rec.asset_name = j.asset_name;
    rec.installed_paths = {j.target_rel};
    rec.installed_sha256 = j.staged_sha256;
    rec.installed_at = j.installed_at;
    state->upsert(std::move(rec));
    return state->save(*state_path, out_error);
}

bool validate_expected_local_before_backup(const ManagedAppStatus& app,
                                           const std::filesystem::path& target_abs,
                                           bool& out_exists,
                                           std::string& out_orig_hash,
                                           std::string& out_error) {
    std::error_code ec;
    out_exists = std::filesystem::exists(target_abs, ec);
    if (ec) {
        out_error = "Failed probing destination before install: " + ec.message();
        return false;
    }
    if (out_exists && !std::filesystem::is_regular_file(target_abs, ec)) {
        out_error = "Destination exists and is not a regular file";
        return false;
    }

    if (out_exists != app.local.installed) {
        out_error = "Target presence changed externally since check; refresh before installing";
        return false;
    }

    if (out_exists) {
        if (!sha256_file(target_abs, out_orig_hash, out_error)) {
            return false;
        }
        if (!app.local.disk_sha256.empty() && out_orig_hash != app.local.disk_sha256) {
            out_error = "Target modified externally since check; refresh and review before updating";
            return false;
        }
    } else {
        out_orig_hash.clear();
    }
    return true;
}

} // namespace

TransactionInstaller::TransactionInstaller(std::filesystem::path sdmc_root,
                                           std::string self_nro_rel_path,
                                           StorageQueryFn storage_query)
    : sdmc_root_(std::move(sdmc_root)),
      self_nro_rel_path_(std::move(self_nro_rel_path)),
      storage_query_(storage_query ? std::move(storage_query) : StorageQueryFn(available_storage_bytes)) {}

std::filesystem::path TransactionInstaller::journal_path() const {
    return resolve_sdmc_path("config/kaiupdater/journal.json", sdmc_root_);
}

std::filesystem::path TransactionInstaller::tmp_dir() const {
    return resolve_sdmc_path("config/kaiupdater/tmp", sdmc_root_);
}

bool TransactionInstaller::has_unresolved_journal() const {
    std::error_code ec;
    const bool exists = std::filesystem::exists(journal_path(), ec);
    return exists || static_cast<bool>(ec);
}

RecoveryOutcome TransactionInstaller::recover_pending_transactions(InstallStateStore* state,
                                                                   const std::filesystem::path* state_path) {
    RecoveryOutcome out;
    const std::filesystem::path jpath = journal_path();
    std::error_code ec;
    const bool exists = std::filesystem::exists(jpath, ec);
    if (ec) {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        out.error = "Unable to inspect transaction journal: " + ec.message();
        return out;
    }
    if (!exists) {
        out.status = RecoveryStatus::Clean;
        return out;
    }

    TransactionJournal j;
    if (!read_journal_strict(jpath, self_nro_rel_path_, j, out.error)) {
        // Preserve corrupt or unsupported journal.json for diagnosis and block installs.
        out.status = RecoveryStatus::CorruptJournalPreserved;
        out.recovery_required = true;
        return out;
    }

    const std::filesystem::path target_abs = resolve_sdmc_path(j.target_rel, sdmc_root_);
    const std::filesystem::path staged_abs = resolve_sdmc_path(j.staged_rel, sdmc_root_);
    const std::filesystem::path backup_abs =
        j.original_existed ? resolve_sdmc_path(j.backup_rel, sdmc_root_) : std::filesystem::path{};

    auto restore_original = [&]() -> bool {
        if (!j.original_existed) {
            if (std::filesystem::exists(target_abs, ec) && !file_matches_sha256(target_abs, j.staged_sha256)) {
                std::filesystem::remove(target_abs, ec);
            }
            return true;
        }
        if (file_matches_sha256(target_abs, j.original_sha256)) {
            return true;
        }
        if (!file_matches_sha256(backup_abs, j.original_sha256)) {
            out.error = "Original backup missing or checksum mismatch during recovery";
            return false;
        }
        std::string mv_err;
        if (!move_file_safe(backup_abs, target_abs, mv_err, true)) {
            out.error = "Failed restoring backup during recovery: " + mv_err;
            return false;
        }
        if (!file_matches_sha256(target_abs, j.original_sha256)) {
            out.error = "Restored target checksum verification failed during recovery";
            return false;
        }
        return true;
    };

    if (j.phase == JournalPhase::Prepared) {
        if (!restore_original()) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            return out;
        }
        std::filesystem::remove(staged_abs, ec);
        if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
        std::filesystem::remove(jpath, ec);
        if (ec) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = "Recovered target but failed removing journal.json";
            return out;
        }
        out.status = RecoveryStatus::Recovered;
        out.summary = "Recovered prepared transaction for " + j.target_rel;
        return out;
    }

    if (j.phase == JournalPhase::Promoting) {
        if (file_matches_sha256(target_abs, j.staged_sha256)) {
            // Promotion actually succeeded prior to crash; finalize state commit.
            std::string state_err;
            if (!persist_state_record(j, state, state_path, state_err)) {
                out.status = RecoveryStatus::Failed;
                out.recovery_required = true;
                out.error = "Promoted binary verified, but state save failed: " + state_err;
                return out;
            }
            out.summary = "Completed promoted transaction for " + j.target_rel;
        } else {
            if (!restore_original()) {
                out.status = RecoveryStatus::Failed;
                out.recovery_required = true;
                return out;
            }
            out.summary = "Restored original binary from interrupted promotion of " + j.target_rel;
        }
        std::filesystem::remove(staged_abs, ec);
        if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
        std::filesystem::remove(jpath, ec);
        if (ec) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = "Recovered target but failed removing journal.json";
            return out;
        }
        out.status = RecoveryStatus::Recovered;
        return out;
    }

    if (j.phase == JournalPhase::Promoted) {
        if (file_matches_sha256(target_abs, j.staged_sha256)) {
            std::string state_err;
            if (!persist_state_record(j, state, state_path, state_err)) {
                out.status = RecoveryStatus::Failed;
                out.recovery_required = true;
                out.error = "Target updated, but state persistence failed during recovery: " + state_err;
                return out;
            }
            out.summary = "Finalized state commit for promoted " + j.target_rel;
        } else {
            if (!restore_original()) {
                out.status = RecoveryStatus::Failed;
                out.recovery_required = true;
                return out;
            }
            out.summary = "Restored backup for mismatched promoted file " + j.target_rel;
        }
        std::filesystem::remove(staged_abs, ec);
        if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
        std::filesystem::remove(jpath, ec);
        if (ec) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = "Finalized recovery but failed removing journal.json";
            return out;
        }
        out.status = RecoveryStatus::Recovered;
        return out;
    }

    // JournalPhase::Committed: state is already saved; finish cleanup idempotently.
    std::filesystem::remove(staged_abs, ec);
    if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
    std::filesystem::remove(jpath, ec);
    if (ec) {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        out.error = "Failed clearing committed journal.json";
        return out;
    }
    out.status = RecoveryStatus::Recovered;
    out.summary = "Cleaned committed transaction metadata for " + j.target_rel;
    return out;
}

InstallResult TransactionInstaller::install_nro(const ManagedAppStatus& app,
                                                GitHubClient& gh,
                                                const AppConfig& config,
                                                InstallStateStore& state,
                                                const std::filesystem::path& state_path,
                                                DownloadProgressFn progress_cb,
                                                const std::atomic<bool>* cancel_flag,
                                                std::uint64_t now_epoch,
                                                InstallFaultPoint fault,
                                                const FsFaultHook& fs_fault_hook) {
    InstallResult res;

    if (has_unresolved_journal()) {
        res.recovery_required = true;
        res.error = "Unresolved transaction journal present; recovery required before installing";
        return res;
    }

    if (app.local.entry.type != PackageType::Nro) {
        res.error = "ZIP package installation is not enabled in v0.1.0";
        return res;
    }
    if (!is_authorized_v1_nro_target(app.local.entry.canonical_target_rel, self_nro_rel_path_)) {
        res.error = "Refused unauthorized or protected destination: " + app.local.entry.canonical_target_rel;
        return res;
    }
    if (!app.release.has_value() || !app.selected_asset.has_value()) {
        res.error = "No resolved release asset to install";
        return res;
    }
    if (app.configured_checksum_missing) {
        res.error = "Configured checksum manifest '" + app.local.entry.sha256_asset +
                    "' missing from release";
        return res;
    }

    const ReleaseAsset& asset = *app.selected_asset;
    std::string expected_sha256 = asset.sha256_digest;

    if (app.checksum_asset.has_value()) {
        std::string sums_text;
        std::string sums_err;
        if (!gh.download_text(app.checksum_asset->download_url, config, 256u * 1024u,
                              cancel_flag, sums_text, sums_err)) {
            res.cancelled = (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) ||
                            sums_err == "Download cancelled";
            res.error = "Failed fetching checksum manifest: " + sums_err;
            return res;
        }
        const auto manifest_hash = parse_checksum_manifest(sums_text, asset.name);
        if (!manifest_hash.has_value()) {
            res.error = "Checksum manifest did not contain valid entry for " + asset.name;
            return res;
        }
        if (!expected_sha256.empty() && expected_sha256 != *manifest_hash) {
            res.error = "Checksum mismatch between GitHub digest and " + app.checksum_asset->name;
            return res;
        }
        expected_sha256 = *manifest_hash;
    }

    // Pre-download SD free-space check (staging + backup + margin).
    std::uint64_t free_bytes = 0;
    std::string sp_err;
    if (!storage_query_(sdmc_root_, free_bytes, sp_err)) {
        res.error = sp_err;
        return res;
    }
    if (asset.size > 0) {
        const std::uint64_t required_pre = asset.size * 2u + kStorageMarginBytes;
        if (free_bytes < required_pre) {
            res.error = "Insufficient SD free space before download";
            return res;
        }
    }

    const std::uint64_t seq = tx_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    const std::string tx_id = sha256_hex(
        app.local.entry.id + "|" + app.local.entry.canonical_target_rel + "|" +
        std::to_string(now_epoch) + "|" + std::to_string(seq)).substr(0, 16);

    const std::string staged_rel = "config/kaiupdater/tmp/tx_" + tx_id + "_stage.part";
    const std::string backup_rel = "config/kaiupdater/tmp/tx_" + tx_id + "_backup.bak";
    const std::filesystem::path staged_abs = resolve_sdmc_path(staged_rel, sdmc_root_);
    const std::filesystem::path backup_abs = resolve_sdmc_path(backup_rel, sdmc_root_);
    const std::filesystem::path target_abs =
        resolve_sdmc_path(app.local.entry.canonical_target_rel, sdmc_root_);
    const std::filesystem::path jpath = journal_path();

    std::error_code ec;
    std::filesystem::remove(staged_abs, ec);
    std::filesystem::create_directories(tmp_dir(), ec);

    std::string dl_err;
    if (!gh.download_asset(asset.download_url, config, staged_abs, asset.size,
                           std::move(progress_cb), cancel_flag, dl_err)) {
        std::filesystem::remove(staged_abs, ec);
        res.cancelled = (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) ||
                        dl_err == "Download cancelled";
        res.error = dl_err;
        return res;
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        std::filesystem::remove(staged_abs, ec);
        res.cancelled = true;
        res.error = "Cancelled after download before verification";
        return res;
    }

    std::string actual_sha256;
    std::string hash_err;
    if (!sha256_file(staged_abs, actual_sha256, hash_err)) {
        std::filesystem::remove(staged_abs, ec);
        res.error = hash_err;
        return res;
    }
    if (!expected_sha256.empty() && actual_sha256 != expected_sha256) {
        std::filesystem::remove(staged_abs, ec);
        res.error = "SHA-256 verification failed for " + asset.name;
        return res;
    }

    const NroMetadata staged_nro = parse_nro_file(staged_abs);
    if (!staged_nro.valid_nro || !staged_nro.valid_aset || !staged_nro.valid_nacp ||
        staged_nro.platform != NroPlatformTarget::Switch2) {
        std::filesystem::remove(staged_abs, ec);
        res.error = staged_nro.platform != NroPlatformTarget::Switch2
            ? "Staged NRO is not built for Switch 2 (missing OUN0 platform=2)"
            : "Staged NRO has invalid NRO0/ASET/NACP structure";
        return res;
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        std::filesystem::remove(staged_abs, ec);
        res.cancelled = true;
        res.error = "Cancelled before commit";
        return res;
    }

    // Revalidate local target right before commit and re-check SD storage.
    bool orig_exists = false;
    std::string orig_sha256;
    std::string val_err;
    if (!validate_expected_local_before_backup(app, target_abs, orig_exists, orig_sha256, val_err)) {
        std::filesystem::remove(staged_abs, ec);
        res.error = val_err;
        return res;
    }

    const std::uint64_t staged_sz = std::filesystem::file_size(staged_abs, ec);
    if (ec || !storage_query_(sdmc_root_, free_bytes, sp_err) ||
        free_bytes < staged_sz + kStorageMarginBytes) {
        std::filesystem::remove(staged_abs, ec);
        res.error = sp_err.empty() ? "Insufficient SD free space to commit transaction" : sp_err;
        return res;
    }

    TransactionJournal j;
    j.schema_version = kJournalSchemaVersion;
    j.tx_id = tx_id;
    j.phase = JournalPhase::Prepared;
    j.repo_id = app.local.entry.id;
    j.repo = app.local.entry.repo;
    j.target_rel = app.local.entry.canonical_target_rel;
    j.staged_rel = staged_rel;
    j.backup_rel = backup_rel;
    j.original_existed = orig_exists;
    j.original_sha256 = orig_sha256;
    j.staged_sha256 = actual_sha256;
    j.staged_size = staged_sz;
    j.release_id = app.release->id;
    j.release_tag = app.release->tag_name;
    j.asset_id = asset.id;
    j.asset_name = asset.name;
    j.installed_at = now_epoch;

    if (fault == InstallFaultPoint::BeforePreparedJournal) {
        std::filesystem::remove(staged_abs, ec);
        res.error = "Simulated fault before Prepared journal";
        return res;
    }

    std::string j_err;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        std::filesystem::remove(staged_abs, ec);
        res.error = j_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterPreparedBeforeBackup) {
        res.recovery_required = true;
        res.error = "Simulated crash after Prepared journal before backup";
        return res;
    }

    if (orig_exists) {
        std::string bk_err;
        if (!move_file_safe(target_abs, backup_abs, bk_err, false, fs_fault_hook)) {
            std::filesystem::remove(staged_abs, ec);
            std::filesystem::remove(jpath, ec);
            res.error = "Failed backing up existing NRO: " + bk_err;
            return res;
        }
    }

    if (fault == InstallFaultPoint::AfterBackupBeforePromotingJournal) {
        res.recovery_required = true;
        res.error = "Simulated crash after backup before Promoting journal";
        return res;
    }

    j.phase = JournalPhase::Promoting;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        if (orig_exists) {
            std::string rb_err;
            if (!move_file_safe(backup_abs, target_abs, rb_err, true)) {
                res.rollback = RollbackOutcome::Failed;
                res.recovery_required = true;
                res.error = j_err + " (and rollback failed: " + rb_err + ")";
                return res;
            }
            res.rollback = RollbackOutcome::Succeeded;
        }
        std::filesystem::remove(staged_abs, ec);
        std::filesystem::remove(jpath, ec);
        res.error = j_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterPromotingJournalBeforeMove) {
        res.recovery_required = true;
        res.error = "Simulated crash after Promoting journal before target promotion";
        return res;
    }

    std::string mv_err;
    const bool promote_ok = (fault != InstallFaultPoint::PromoteMoveFails) &&
                            move_file_safe(staged_abs, target_abs, mv_err, true, fs_fault_hook) &&
                            file_matches_sha256(target_abs, actual_sha256);
    if (!promote_ok) {
        if (fault == InstallFaultPoint::PromoteMoveFails) {
            mv_err = "Simulated promote move failure";
        }
        if (orig_exists) {
            std::string rb_err;
            if (!move_file_safe(backup_abs, target_abs, rb_err, true)) {
                res.rollback = RollbackOutcome::Failed;
                res.recovery_required = true;
                res.error = "Failed promoting staged NRO (" + mv_err +
                            ") AND rollback failed (" + rb_err + ")";
                return res;
            }
            res.rollback = RollbackOutcome::Succeeded;
        } else if (std::filesystem::exists(target_abs, ec)) {
            std::filesystem::remove(target_abs, ec);
        }
        std::filesystem::remove(staged_abs, ec);
        std::filesystem::remove(jpath, ec);
        res.error = "Failed promoting staged NRO: " + mv_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterPromoteBeforePromotedJournal) {
        res.recovery_required = true;
        res.error = "Simulated crash after target promotion before Promoted journal";
        return res;
    }

    j.phase = JournalPhase::Promoted;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        res.recovery_required = true;
        res.error = "Target promoted, but journal update failed (backup preserved): " + j_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterPromotedBeforeStateSave) {
        res.recovery_required = true;
        res.error = "Simulated crash after Promoted journal before state.json save";
        return res;
    }

    std::string state_err;
    if (!persist_state_record(j, &state, &state_path, state_err)) {
        // Preserve backup and Promoted journal so startup recovery can commit state.json or restore.
        res.recovery_required = true;
        res.error = "State persistence failed (backup and journal preserved): " + state_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterStateSaveBeforeCommittedJournal) {
        res.recovery_required = true;
        res.error = "Simulated crash after state.json save before Committed journal";
        return res;
    }

    j.phase = JournalPhase::Committed;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        res.recovery_required = true;
        res.error = "State saved, but Committed journal write failed: " + j_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterCommittedBeforeCleanup) {
        res.recovery_required = true;
        res.error = "Simulated crash after Committed journal before cleanup";
        return res;
    }

    if (orig_exists) {
        std::filesystem::remove(backup_abs, ec);
    }
    std::filesystem::remove(staged_abs, ec);
    std::filesystem::remove(jpath, ec);

    res.ok = true;
    res.installed_sha256 = actual_sha256;
    return res;
}

} // namespace kaiupdater
