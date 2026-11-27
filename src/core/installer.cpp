#include "kaiupdater/installer.hpp"

#include <cstdio>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/sha256.hpp"
#include "yyjson.h"

namespace kaiupdater {

namespace {

std::string sanitize_id(std::string_view id) {
    std::string out;
    out.reserve(id.size());
    for (const char ch : id) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (std::isalnum(u) || ch == '-' || ch == '_') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    if (out.size() > 64) {
        out.resize(64);
    }
    return out;
}

const char* phase_to_str(JournalPhase p) {
    switch (p) {
    case JournalPhase::Staged: return "staged";
    case JournalPhase::BackedUp: return "backed_up";
    case JournalPhase::Committed: return "committed";
    }
    return "staged";
}

JournalPhase str_to_phase(std::string_view s) {
    if (s == "backed_up") return JournalPhase::BackedUp;
    if (s == "committed") return JournalPhase::Committed;
    return JournalPhase::Staged;
}

bool write_journal(const std::filesystem::path& jpath,
                   const TransactionJournal& j,
                   std::string& out_error) {
    yyjson_mut_doc* doc = yyjson_mut_doc_new(nullptr);
    if (!doc) {
        out_error = "OOM allocating journal";
        return false;
    }
    yyjson_mut_val* root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_int(doc, root, "schema_version", 1);
    yyjson_mut_obj_add_strcpy(doc, root, "phase", phase_to_str(j.phase));
    yyjson_mut_obj_add_strcpy(doc, root, "repo_id", j.repo_id.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "target_rel", j.target_rel.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "staged_rel", j.staged_rel.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "backup_rel", j.backup_rel.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "expected_sha256", j.expected_sha256.c_str());

    std::size_t len = 0;
    char* json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &len);
    yyjson_mut_doc_free(doc);
    if (!json) {
        out_error = "Failed serializing journal.json";
        return false;
    }
    const bool ok = write_file_atomic(jpath, std::string_view(json, len), out_error);
    std::free(json);
    return ok;
}

bool read_journal(const std::filesystem::path& jpath,
                  TransactionJournal& out,
                  std::string& out_error) {
    std::string text;
    if (!read_file_bounded(jpath, 256u * 1024u, text, out_error)) {
        return false;
    }

    yyjson_read_err err{};
    yyjson_doc* doc = yyjson_read_opts(text.data(), text.size(), 0, nullptr, &err);
    if (!doc) {
        out_error = "Corrupt journal.json";
        return false;
    }
    yyjson_val* root = yyjson_doc_get_root(doc);
    auto get_s = [root](const char* k) -> std::string {
        yyjson_val* v = yyjson_is_obj(root) ? yyjson_obj_get(root, k) : nullptr;
        return (v && yyjson_is_str(v)) ? std::string(yyjson_get_str(v), yyjson_get_len(v)) : std::string{};
    };
    out.phase = str_to_phase(get_s("phase"));
    out.repo_id = get_s("repo_id");
    out.target_rel = get_s("target_rel");
    out.staged_rel = get_s("staged_rel");
    out.backup_rel = get_s("backup_rel");
    out.expected_sha256 = get_s("expected_sha256");
    yyjson_doc_free(doc);
    return !out.target_rel.empty();
}

} // namespace

TransactionInstaller::TransactionInstaller(std::filesystem::path sdmc_root,
                                           std::string self_nro_rel_path)
    : sdmc_root_(std::move(sdmc_root)),
      self_nro_rel_path_(std::move(self_nro_rel_path)) {}

std::filesystem::path TransactionInstaller::journal_path() const {
    return resolve_sdmc_path("config/kaiupdater/journal.json", sdmc_root_);
}

std::filesystem::path TransactionInstaller::tmp_dir() const {
    return resolve_sdmc_path("config/kaiupdater/tmp", sdmc_root_);
}

bool TransactionInstaller::recover_pending_transactions(std::string& out_summary,
                                                        std::string& out_error) {
    out_summary.clear();
    out_error.clear();
    const std::filesystem::path jpath = journal_path();
    std::error_code ec;
    if (!std::filesystem::exists(jpath, ec)) {
        return true;
    }

    TransactionJournal j;
    if (!read_journal(jpath, j, out_error)) {
        std::filesystem::remove(jpath, ec);
        return false;
    }

    if (is_protected_path(j.target_rel, self_nro_rel_path_)) {
        std::filesystem::remove(jpath, ec);
        out_error = "Refused recovery against protected path";
        return false;
    }

    const std::filesystem::path target_abs = resolve_sdmc_path(j.target_rel, sdmc_root_);
    const std::filesystem::path staged_abs =
        j.staged_rel.empty() ? std::filesystem::path{} : resolve_sdmc_path(j.staged_rel, sdmc_root_);
    const std::filesystem::path backup_abs =
        j.backup_rel.empty() ? std::filesystem::path{} : resolve_sdmc_path(j.backup_rel, sdmc_root_);

    if (j.phase == JournalPhase::Staged) {
        if (!staged_abs.empty()) std::filesystem::remove(staged_abs, ec);
        std::filesystem::remove(jpath, ec);
        out_summary = "Cleaned incomplete staged download for " + j.target_rel;
        return true;
    }

    if (j.phase == JournalPhase::BackedUp) {
        bool target_ok = false;
        if (std::filesystem::is_regular_file(target_abs, ec) && !j.expected_sha256.empty()) {
            std::string actual_hash;
            std::string herr;
            if (sha256_file(target_abs, actual_hash, herr) && actual_hash == j.expected_sha256) {
                target_ok = true;
            }
        }
        if (!target_ok && !backup_abs.empty() && std::filesystem::is_regular_file(backup_abs, ec)) {
            std::string mv_err;
            if (!move_file_safe(backup_abs, target_abs, mv_err)) {
                out_error = "Failed restoring backup during recovery: " + mv_err;
                return false;
            }
            out_summary = "Restored backup for interrupted update of " + j.target_rel;
        } else {
            out_summary = "Completed interrupted transaction cleanup for " + j.target_rel;
        }
        if (!staged_abs.empty()) std::filesystem::remove(staged_abs, ec);
        if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
        std::filesystem::remove(jpath, ec);
        return true;
    }

    // Committed
    if (!staged_abs.empty()) std::filesystem::remove(staged_abs, ec);
    if (!backup_abs.empty()) std::filesystem::remove(backup_abs, ec);
    std::filesystem::remove(jpath, ec);
    out_summary = "Cleared finalized transaction journal for " + j.target_rel;
    return true;
}

InstallResult TransactionInstaller::install_nro(const ManagedAppStatus& app,
                                                GitHubClient& gh,
                                                const AppConfig& config,
                                                InstallStateStore& state,
                                                const std::filesystem::path& state_path,
                                                DownloadProgressFn progress_cb,
                                                const std::atomic<bool>* cancel_flag,
                                                std::uint64_t now_epoch,
                                                InstallFaultPoint fault) {
    InstallResult res;
    if (app.local.entry.type != PackageType::Nro) {
        res.error = "ZIP package installation is not enabled in v0.1.0";
        return res;
    }
    if (is_protected_path(app.local.entry.canonical_target_rel, self_nro_rel_path_)) {
        res.error = "Refused write to protected path: " + app.local.entry.canonical_target_rel;
        return res;
    }
    if (!app.release.has_value() || !app.selected_asset.has_value()) {
        res.error = "No resolved release asset to install";
        return res;
    }

    const ReleaseAsset& asset = *app.selected_asset;
    std::string expected_sha256 = asset.sha256_digest;

    if (app.checksum_asset.has_value()) {
        std::string sums_text;
        std::string sums_err;
        if (!gh.download_text(app.checksum_asset->download_url, config, 256u * 1024u,
                              cancel_flag, sums_text, sums_err)) {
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

    const std::string tag = sanitize_id(app.local.entry.id);
    const std::string staged_rel = "config/kaiupdater/tmp/stage_" + tag + ".part";
    const std::string backup_rel = "config/kaiupdater/tmp/backup_" + tag + ".bak";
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
    if (!staged_nro.valid_nro || !staged_nro.valid_aset) {
        std::filesystem::remove(staged_abs, ec);
        res.error = "Staged file is not a valid Switch NRO with ASET metadata";
        return res;
    }

    TransactionJournal j;
    j.phase = JournalPhase::Staged;
    j.repo_id = app.local.entry.id;
    j.target_rel = app.local.entry.canonical_target_rel;
    j.staged_rel = staged_rel;
    j.backup_rel = backup_rel;
    j.expected_sha256 = actual_sha256;

    std::string j_err;
    if (!write_journal(jpath, j, j_err)) {
        std::filesystem::remove(staged_abs, ec);
        res.error = j_err;
        return res;
    }

    const bool had_existing = std::filesystem::is_regular_file(target_abs, ec);
    if (had_existing) {
        std::string bk_err;
        if (!move_file_safe(target_abs, backup_abs, bk_err)) {
            std::filesystem::remove(staged_abs, ec);
            std::filesystem::remove(jpath, ec);
            res.error = "Failed backing up existing NRO: " + bk_err;
            return res;
        }
        j.phase = JournalPhase::BackedUp;
        if (!write_journal(jpath, j, j_err)) {
            std::string rb_err;
            (void)move_file_safe(backup_abs, target_abs, rb_err);
            std::filesystem::remove(staged_abs, ec);
            std::filesystem::remove(jpath, ec);
            res.rolled_back = true;
            res.error = j_err;
            return res;
        }
    }

    if (fault == InstallFaultPoint::AfterBackupBeforePromote) {
        res.error = "Simulated fault after backup before promote";
        return res;
    }

    std::string mv_err;
    if (!move_file_safe(staged_abs, target_abs, mv_err)) {
        if (had_existing && std::filesystem::is_regular_file(backup_abs, ec)) {
            std::string rb_err;
            (void)move_file_safe(backup_abs, target_abs, rb_err);
            res.rolled_back = true;
        }
        std::filesystem::remove(staged_abs, ec);
        std::filesystem::remove(jpath, ec);
        res.error = "Failed promoting staged NRO: " + mv_err;
        return res;
    }

    if (fault == InstallFaultPoint::AfterPromoteBeforeJournalCommit) {
        res.error = "Simulated fault after promote before journal commit";
        return res;
    }

    j.phase = JournalPhase::Committed;
    (void)write_journal(jpath, j, j_err);

    InstallationRecord rec;
    rec.repo_id = app.local.entry.id;
    rec.repo = app.local.entry.repo;
    rec.target_path = app.local.entry.canonical_target_rel;
    rec.release_id = app.release->id;
    rec.release_tag = app.release->tag_name;
    rec.asset_id = asset.id;
    rec.asset_name = asset.name;
    rec.installed_paths = {app.local.entry.canonical_target_rel};
    rec.installed_sha256 = actual_sha256;
    rec.installed_at = now_epoch;
    state.upsert(std::move(rec));

    std::string state_err;
    (void)state.save(state_path, state_err);

    if (had_existing) {
        std::filesystem::remove(backup_abs, ec);
    }
    std::filesystem::remove(jpath, ec);

    res.ok = true;
    res.installed_sha256 = actual_sha256;
    return res;
}

} // namespace kaiupdater
