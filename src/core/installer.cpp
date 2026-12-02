#include "kaiupdater/installer.hpp"

#include <cctype>
#include <cstdlib>
#include <cstdio>
#include <unistd.h>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/sha256.hpp"
#include "kaiupdater/zip_nro_extractor.hpp"
#include "yyjson.h"

namespace kaiupdater {

namespace {

struct ZipInstallHints {
    std::string member;
    std::string extracted_sha256;
};

ZipInstallHints zip_hints_from_asset(const ReleaseAsset& asset) {
    ZipInstallHints hints;
    constexpr std::string_view kPrefix = "kaiupdater-zip-nro;";
    const std::string_view text = asset.content_type;
    if (text.compare(0, kPrefix.size(), kPrefix) != 0) {
        return hints;
    }
    std::size_t pos = kPrefix.size();
    while (pos < text.size()) {
        const std::size_t semi = text.find(';', pos);
        const std::string_view field = text.substr(pos, semi == std::string_view::npos ? std::string_view::npos : semi - pos);
        constexpr std::string_view kMember = "member=";
        constexpr std::string_view kSha = "nro_sha256=";
        if (field.compare(0, kMember.size(), kMember) == 0) {
            hints.member = std::string(field.substr(kMember.size()));
        } else if (field.compare(0, kSha.size(), kSha) == 0) {
            hints.extracted_sha256 = std::string(field.substr(kSha.size()));
        }
        if (semi == std::string_view::npos) {
            break;
        }
        pos = semi + 1;
    }
    return hints;
}

} // namespace

std::string single_nro_zip_content_type(std::string_view expected_member_path,
                                        std::string_view expected_extracted_nro_sha256) {
    std::string out = "kaiupdater-zip-nro";
    if (!expected_member_path.empty()) {
        out += ";member=";
        out.append(expected_member_path);
    }
    if (!expected_extracted_nro_sha256.empty()) {
        out += ";nro_sha256=";
        out.append(expected_extracted_nro_sha256);
    }
    return out;
}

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

bool journal_paths_match_tx(const TransactionJournal& j, std::string& out_error) {
    if (j.staged_rel != transaction_stage_rel(j.tx_id)) {
        out_error = "Journal staged_rel does not match tx_id";
        return false;
    }
    const std::string expect_backup = transaction_backup_rel(j.tx_id);
    if (j.original_existed) {
        if (j.backup_rel != expect_backup) {
            out_error = "Journal backup_rel does not match tx_id";
            return false;
        }
    } else if (!j.backup_rel.empty() && j.backup_rel != expect_backup) {
        out_error = "Journal backup_rel does not match tx_id";
        return false;
    }
    return true;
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
    yyjson_mut_obj_add_strcpy(doc, root, "package_id", j.package_id.c_str());
    yyjson_mut_obj_add_uint(doc, root, "github_repo_id", j.github_repo_id);
    yyjson_mut_obj_add_strcpy(doc, root, "nacp_version", j.nacp_version.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "repo", j.repo.c_str());
    yyjson_mut_obj_add_strcpy(doc, root, "canonical_target_rel", j.canonical_target_rel.c_str());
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
    out.package_id = get_s("package_id");
    out.github_repo_id = get_u("github_repo_id");
    out.nacp_version = get_s("nacp_version");
    out.repo = get_s("repo");
    out.canonical_target_rel = get_s("canonical_target_rel");
    if (out.canonical_target_rel.empty()) out.canonical_target_rel = get_s("target_rel");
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
    const auto normalized = normalize_sdmc_relative_path(out.canonical_target_rel);
    if (!normalized || *normalized != out.canonical_target_rel ||
        !is_authorized_v1_nro_target(out.canonical_target_rel, self_nro_rel_path)) {
        out_error = "Journal target_rel is unauthorized or protected: " + out.canonical_target_rel;
        return false;
    }
    if (!journal_paths_match_tx(out, out_error)) {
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
                          const std::filesystem::path& sdmc_root,
                          InstallStateStore* state,
                          const std::filesystem::path* state_path,
                          std::string& out_error) {
    if (!state || !state_path) {
        return true;
    }
    InstallStateStore disk;
    if (!disk.load(*state_path, out_error)) {
        out_error = "Refusing to overwrite unreadable state.json: " + out_error;
        return false;
    }
    state->merge_missing_from(disk);
    InstallationRecord rec;
    rec.canonical_target_rel = j.canonical_target_rel;
    rec.package_id = j.package_id;
    rec.github_repo_id = j.github_repo_id;
    rec.nacp_version = j.nacp_version;
    rec.repo = j.repo;
    rec.target_path = j.canonical_target_rel;
    rec.release_id = j.release_id;
    rec.release_tag = j.release_tag;
    rec.asset_id = j.asset_id;
    rec.asset_name = j.asset_name;
    rec.installed_paths = {j.canonical_target_rel};
    rec.installed_sha256 = j.staged_sha256;
    rec.installed_at = j.installed_at;
    const bool replace_case_equivalent = count_physical_case_matches(sdmc_root, j.canonical_target_rel) <= 1;
    state->upsert(std::move(rec), replace_case_equivalent);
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
        if (out_orig_hash != app.local.disk_sha256) {
            out_error = "Target modified externally since check; refresh and review before updating";
            return false;
        }
    } else {
        out_orig_hash.clear();
    }
    return true;
}

} // namespace

std::string make_transaction_id(std::string_view repo_id,
                                std::string_view target_rel,
                                std::uint64_t now_epoch,
                                std::uint64_t sequence,
                                std::uint64_t pid,
                                std::uint64_t nonce,
                                int attempt) {
    const std::string material =
        std::string(repo_id) + "|" + std::string(target_rel) + "|" +
        std::to_string(now_epoch) + "|" + std::to_string(sequence) + "|" +
        std::to_string(pid) + "|" + std::to_string(nonce) + "|" +
        std::to_string(attempt);
    return sha256_hex(material).substr(0, 16);
}

std::string transaction_stage_rel(std::string_view tx_id) {
    return std::string("config/kaiupdater/tmp/tx_") + std::string(tx_id) + "_stage.part";
}

std::string transaction_backup_rel(std::string_view tx_id) {
    return std::string("config/kaiupdater/tmp/tx_") + std::string(tx_id) + "_backup.bak";
}

TransactionInstaller::TransactionInstaller(std::filesystem::path sdmc_root,
                                           std::string self_nro_rel_path,
                                           StorageQueryFn storage_query)
    : sdmc_root_(std::move(sdmc_root)),
      self_nro_rel_path_(std::move(self_nro_rel_path)),
      storage_query_(storage_query ? std::move(storage_query) : StorageQueryFn(available_storage_bytes)) {}

void TransactionInstaller::set_install_plan(const InstallPlan& plan) {
    install_plan_ = plan;
}

std::filesystem::path TransactionInstaller::journal_path() const {
    return resolve_sdmc_path("config/kaiupdater/journal.json", sdmc_root_);
}

std::filesystem::path TransactionInstaller::tmp_dir() const {
    return resolve_sdmc_path("config/kaiupdater/tmp", sdmc_root_);
}

bool TransactionInstaller::has_unresolved_journal() const {
    std::error_code ec;
    const std::filesystem::path jpath = journal_path();
    if (std::filesystem::exists(jpath, ec) || ec || metadata_sidecar_exists(jpath)) {
        return true;
    }
    const std::filesystem::path state_path = resolve_sdmc_path("config/kaiupdater/state.json", sdmc_root_);
    return metadata_sidecar_exists(state_path);
}

RecoveryOutcome TransactionInstaller::recover_pending_transactions(InstallStateStore* state,
                                                                   const std::filesystem::path* state_path) {
    RecoveryOutcome out;
    if (state_path) {
        const MetadataReconcileResult state_meta = reconcile_metadata_file(*state_path);
        if (state_meta.presence == MetadataPresence::Unresolved) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = state_meta.error.empty()
                ? "Unresolved state.json recovery metadata"
                : state_meta.error;
            return out;
        }
    }

    const std::filesystem::path jpath = journal_path();
    const MetadataReconcileResult journal_meta = reconcile_metadata_file(jpath);
    if (journal_meta.presence == MetadataPresence::Unresolved) {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        out.error = journal_meta.error.empty()
            ? "Unresolved journal.json recovery metadata"
            : journal_meta.error;
        return out;
    }
    if (journal_meta.presence == MetadataPresence::Absent) {
        if (state_path && metadata_sidecar_exists(*state_path)) {
            InstallStateStore probe;
            std::string state_err;
            if (!probe.load(*state_path, state_err)) {
                out.status = RecoveryStatus::Failed;
                out.recovery_required = true;
                out.error = "Unresolved state.json recovery metadata: " + state_err;
                return out;
            }
        }
        out.status = RecoveryStatus::Clean;
        return out;
    }

    TransactionJournal j;
    if (!read_journal_strict(jpath, self_nro_rel_path_, j, out.error)) {
        // Preserve corrupt or unsupported journal.json, including any `.prev`, for diagnosis.
        out.status = RecoveryStatus::CorruptJournalPreserved;
        out.recovery_required = true;
        return out;
    }
    std::string pred_err;
    if (!discard_metadata_predecessor(jpath, pred_err)) {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        out.error = pred_err;
        return out;
    }

    const std::filesystem::path target_abs = resolve_sdmc_path(j.canonical_target_rel, sdmc_root_);
    const std::filesystem::path staged_abs = resolve_sdmc_path(j.staged_rel, sdmc_root_);
    const std::filesystem::path backup_abs =
        j.original_existed ? resolve_sdmc_path(j.backup_rel, sdmc_root_) : std::filesystem::path{};

    enum class TargetClass { Absent, Staged, Original, Conflict };
    const auto classify_target = [&]() -> TargetClass {
        if (!has_safe_sdmc_path(target_abs, sdmc_root_)) return TargetClass::Conflict;
        std::error_code probe_ec;
        if (!std::filesystem::exists(target_abs, probe_ec)) {
            return probe_ec ? TargetClass::Conflict : TargetClass::Absent;
        }
        if (file_matches_sha256(target_abs, j.staged_sha256)) {
            return TargetClass::Staged;
        }
        if (j.original_existed && file_matches_sha256(target_abs, j.original_sha256)) {
            return TargetClass::Original;
        }
        return TargetClass::Conflict;
    };

    auto restore_original = [&]() -> bool {
        const TargetClass klass = classify_target();
        if (klass == TargetClass::Conflict) {
            out.error = "Recovery conflict: " + j.canonical_target_rel +
                        " matches neither the original nor the staged binary";
            return false;
        }
        if (klass == TargetClass::Original || !j.original_existed) {
            return true;
        }
        if (!file_matches_sha256(backup_abs, j.original_sha256)) {
            out.error = "Original backup missing or checksum mismatch during recovery";
            return false;
        }
        // Only replace a target that is absent or is the staged bytes we wrote.
        if (klass == TargetClass::Staged || klass == TargetClass::Absent) {
            std::string mv_err;
            if (!move_file_safe(backup_abs, target_abs, mv_err, klass == TargetClass::Staged)) {
                out.error = "Failed restoring backup during recovery: " + mv_err;
                return false;
            }
        }
        if (!file_matches_sha256(target_abs, j.original_sha256)) {
            out.error = "Restored target checksum verification failed during recovery";
            return false;
        }
        return true;
    };

    auto remove_artifact = [&](const std::filesystem::path& artifact, const char* label) -> bool {
        if (artifact.empty()) {
            return true;
        }
        // Sidecars go first. Removing the primary while `.prev` remains would
        // resurrect the previous file on the next reconcile.
        const std::filesystem::path prev = std::filesystem::path(artifact.string() + ".prev");
        const std::filesystem::path tmp = std::filesystem::path(artifact.string() + ".tmp");
        for (const auto& [extra, extra_label] : {std::pair{&prev, ".prev"}, std::pair{&tmp, ".tmp"}}) {
            std::error_code rm_ec;
            if (!std::filesystem::exists(*extra, rm_ec)) {
                if (rm_ec) {
                    out.error = std::string("Failed probing ") + label + extra_label + ": " + rm_ec.message();
                    return false;
                }
            } else {
                std::filesystem::remove(*extra, rm_ec);
                if (rm_ec || std::filesystem::exists(*extra)) {
                    out.error = std::string("Failed removing ") + label + extra_label;
                    return false;
                }
            }
        }
        std::error_code rm_ec;
        if (!std::filesystem::exists(artifact, rm_ec)) {
            if (rm_ec) {
                out.error = std::string("Failed probing ") + label + ": " + rm_ec.message();
                return false;
            }
            return true;
        }
        std::filesystem::remove(artifact, rm_ec);
        if (rm_ec || std::filesystem::exists(artifact)) {
            out.error = std::string("Failed removing ") + label +
                        (rm_ec ? (": " + rm_ec.message()) : "");
            return false;
        }
        return true;
    };

    auto cleanup_recovered = [&]() -> bool {
        if (!remove_artifact(backup_abs, "backup")) {
            return false;
        }
        if (!remove_artifact(staged_abs, "staged file")) {
            return false;
        }
        if (!remove_artifact(jpath, "journal.json")) {
            return false;
        }
        return true;
    };

    const auto mark_cleanup_failed = [&]() {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        if (out.error.empty()) {
            out.error = "Recovered target but failed removing recovery metadata";
        }
    };

    const TargetClass klass = classify_target();
    if (klass == TargetClass::Conflict) {
        out.status = RecoveryStatus::Failed;
        out.recovery_required = true;
        out.error = "Recovery conflict: " + j.canonical_target_rel +
                    " matches neither the original nor the staged binary";
        return out;
    }

    if (j.phase == JournalPhase::Committed) {
        if (klass != TargetClass::Staged) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = "Committed transaction target is missing or does not match the staged binary";
            return out;
        }
        if (!cleanup_recovered()) {
            mark_cleanup_failed();
            return out;
        }
        out.status = RecoveryStatus::Recovered;
        out.summary = "Cleaned committed transaction metadata for " + j.canonical_target_rel;
        return out;
    }

    if (klass == TargetClass::Staged) {
        std::string state_err;
        if (!persist_state_record(j, sdmc_root_, state, state_path, state_err)) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            out.error = "Promoted binary verified, but state save failed: " + state_err;
            return out;
        }
        out.summary = "Finalized promoted transaction for " + j.canonical_target_rel;
    } else {
        if (!restore_original()) {
            out.status = RecoveryStatus::Failed;
            out.recovery_required = true;
            return out;
        }
        out.summary = "Restored original binary for interrupted transaction of " + j.canonical_target_rel;
    }
    if (!cleanup_recovered()) {
        mark_cleanup_failed();
        return out;
    }
    out.status = RecoveryStatus::Recovered;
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

    const auto& rel = app.local.entry.canonical_target_rel;
    const auto normalized = normalize_sdmc_relative_path(rel);
    if (!normalized || *normalized != rel || !is_authorized_v1_nro_target(rel, self_nro_rel_path_) ||
        !is_eligible_component(rel) || !is_eligible_repo(app.local.entry.repo)) {
        res.error = "Refused unauthorized or protected destination: " + app.local.entry.canonical_target_rel;
        return res;
    }
    const InstallPlan& plan = install_plan_;
    const bool single_nro_zip = app.local.entry.type == PackageType::Zip ||
                                plan.package_type == PackageType::Zip ||
                                plan.is_single_nro_zip;
    if (!single_nro_zip && app.local.entry.type != PackageType::Nro) {
        res.error = "Unsupported package type";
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
    ZipInstallHints zip_hints = single_nro_zip ? zip_hints_from_asset(asset) : ZipInstallHints{};
    if (!plan.expected_zip_nro_member.empty()) {
        zip_hints.member = plan.expected_zip_nro_member;
    }
    if (!plan.expected_extracted_nro_sha256.empty()) {
        zip_hints.extracted_sha256 = plan.expected_extracted_nro_sha256;
    }
    std::string expected_sha256 = !plan.expected_sha256.empty() ? plan.expected_sha256 : asset.sha256_digest;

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
        // Reserve archive download plus estimated extracted NRO staging headroom;
        // exact extracted NRO size + margin is re-checked right after extraction.
        const std::uint64_t required_pre = single_nro_zip
            ? asset.size * 4u + kStorageMarginBytes
            : asset.size * 2u + kStorageMarginBytes;
        if (free_bytes < required_pre) {
            res.error = "Insufficient SD free space before download";
            return res;
        }
    }

    const std::uint64_t seq = tx_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::uint64_t nonce = 0;
    if (const char* fixed_nonce = std::getenv("KAIUPDATER_TEST_TX_NONCE")) {
        nonce = std::strtoull(fixed_nonce, nullptr, 10);
    } else if (std::FILE* urandom = std::fopen("/dev/urandom", "rb")) {
        if (std::fread(&nonce, 1, sizeof(nonce), urandom) != sizeof(nonce)) {
            nonce = 0;
        }
        std::fclose(urandom);
    }
    const auto pid = static_cast<std::uint64_t>(::getpid());
    const auto artifact_blocked = [](const std::filesystem::path& path) {
        std::error_code probe_ec;
        return std::filesystem::exists(path, probe_ec) || probe_ec || metadata_sidecar_exists(path);
    };

    std::string tx_id;
    std::string staged_rel;
    std::string backup_rel;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const std::string candidate = make_transaction_id(
            app.local.entry.id, app.local.entry.canonical_target_rel,
            now_epoch, seq, pid, nonce, attempt);
        const std::string stage_rel = transaction_stage_rel(candidate);
        const std::string back_rel = transaction_backup_rel(candidate);
        if (artifact_blocked(resolve_sdmc_path(stage_rel, sdmc_root_)) ||
            artifact_blocked(resolve_sdmc_path(back_rel, sdmc_root_))) {
            continue;
        }
        tx_id = candidate;
        staged_rel = stage_rel;
        backup_rel = back_rel;
        break;
    }
    if (tx_id.empty()) {
        res.recovery_required = true;
        res.error = "Refusing to overwrite existing recovery artifacts";
        return res;
    }

    const std::filesystem::path payload_abs = resolve_sdmc_path(staged_rel, sdmc_root_);
    const std::filesystem::path download_abs = single_nro_zip
        ? std::filesystem::path(payload_abs.string() + ".zip")
        : payload_abs;
    const std::filesystem::path staged_abs = payload_abs;
    const std::filesystem::path backup_abs = resolve_sdmc_path(backup_rel, sdmc_root_);
    const std::filesystem::path target_abs =
        resolve_sdmc_path(app.local.entry.canonical_target_rel, sdmc_root_);
    const std::filesystem::path jpath = journal_path();

    std::error_code ec;
    std::filesystem::create_directories(tmp_dir(), ec);

    std::string dl_err;
    if (!gh.download_asset(asset.download_url, config, download_abs, asset.size,
                           std::move(progress_cb), cancel_flag, dl_err)) {
        std::filesystem::remove(download_abs, ec);
        res.cancelled = (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) ||
                        dl_err == "Download cancelled";
        res.error = dl_err;
        return res;
    }

    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        std::filesystem::remove(download_abs, ec);
        res.cancelled = true;
        res.error = "Cancelled after download before verification";
        return res;
    }

    std::string downloaded_sha256;
    std::string hash_err;
    if (!sha256_file(download_abs, downloaded_sha256, hash_err)) {
        std::filesystem::remove(download_abs, ec);
        res.error = hash_err;
        return res;
    }
    if (!expected_sha256.empty() && downloaded_sha256 != expected_sha256) {
        std::filesystem::remove(download_abs, ec);
        res.error = "SHA-256 verification failed for " + asset.name;
        return res;
    }

    std::string actual_sha256 = downloaded_sha256;
    if (single_nro_zip) {
        std::uint64_t extracted_size = 0;
        std::string extract_err;
        if (!extract_single_nro_from_zip(download_abs, staged_abs, zip_hints.member,
                                         zip_hints.extracted_sha256, ZipExtractLimits{},
                                         actual_sha256, extracted_size, extract_err)) {
            std::filesystem::remove(download_abs, ec);
            std::filesystem::remove(staged_abs, ec);
            res.error = extract_err;
            const auto report_path = jpath.parent_path() / "last-install-error.log";
            const std::string report = "KaiUpdater ZIP install failure\n"
                "Time (Unix seconds): " + std::to_string(now_epoch) +
                "\nExpected archive size: " + std::to_string(asset.size) +
                "\nDownloaded SHA-256: " + downloaded_sha256 +
                "\nExpected archive SHA-256: " + expected_sha256 +
                "\nExpected NRO SHA-256: " + zip_hints.extracted_sha256 +
                "\nError: " + extract_err + "\n";
            std::string report_error;
            if (has_safe_sdmc_path(report_path, sdmc_root_) && write_file_atomic(report_path, report, report_error)) {
                res.error += "\nReport: config/kaiupdater/last-install-error.log";
            }
            return res;
        }
        std::filesystem::remove(download_abs, ec);
        if (ec || std::filesystem::exists(download_abs)) {
            std::filesystem::remove(staged_abs, ec);
            res.error = "Failed removing downloaded ZIP after extraction";
            return res;
        }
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
    if (!has_safe_sdmc_path(target_abs, sdmc_root_)) {
        std::filesystem::remove(staged_abs, ec);
        res.error = "Destination contains a symbolic link or is inaccessible";
        return res;
    }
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
    j.package_id = app.local.entry.package_id;
    j.github_repo_id = app.local.entry.github_repo_id;
    j.nacp_version = staged_nro.display_version;
    j.repo = app.local.entry.repo;
    j.canonical_target_rel = app.local.entry.canonical_target_rel;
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

    auto rollback_verified = [&](const std::string& why) -> bool {
        auto refuse = [&](const std::string& detail) {
            res.rollback = RollbackOutcome::Failed;
            res.recovery_required = true;
            res.error = why + " (" + detail + ")";
        };
        std::error_code probe_ec;
        const bool target_exists = std::filesystem::exists(target_abs, probe_ec);
        if (probe_ec) {
            refuse("failed probing target during rollback: " + probe_ec.message());
            return false;
        }
        if (!orig_exists) {
            if (target_exists && file_matches_sha256(target_abs, actual_sha256)) {
                std::filesystem::remove(target_abs, probe_ec);
                if (probe_ec || std::filesystem::exists(target_abs)) {
                    refuse("failed removing partial target");
                    return false;
                }
            } else if (target_exists) {
                refuse("rollback refused: unexpected target contents");
                return false;
            }
            res.rollback = RollbackOutcome::Succeeded;
            return true;
        }
        if (target_exists &&
            !file_matches_sha256(target_abs, orig_sha256) &&
            !file_matches_sha256(target_abs, actual_sha256)) {
            refuse("rollback refused: target matches neither original nor staged binary");
            return false;
        }
        if (file_matches_sha256(target_abs, orig_sha256)) {
            res.rollback = RollbackOutcome::Succeeded;
            return true;
        }
        if (!file_matches_sha256(backup_abs, orig_sha256)) {
            refuse("rollback refused: backup checksum mismatch");
            return false;
        }
        std::string rb_err;
        if (!move_file_safe(backup_abs, target_abs, rb_err, true) ||
            !file_matches_sha256(target_abs, orig_sha256)) {
            refuse(rb_err.empty() ? "rollback target checksum mismatch" : rb_err);
            return false;
        }
        res.rollback = RollbackOutcome::Succeeded;
        return true;
    };
    auto remove_metadata_tree = [&](const std::filesystem::path& artifact) -> bool {
        std::error_code rm_ec;
        for (const char* suffix : {".prev", ".tmp", ""}) {
            std::filesystem::path candidate = artifact;
            candidate += suffix;
            if (!std::filesystem::exists(candidate, rm_ec)) {
                if (rm_ec) {
                    return false;
                }
                continue;
            }
            std::filesystem::remove(candidate, rm_ec);
            if (rm_ec || std::filesystem::exists(candidate)) {
                return false;
            }
        }
        return true;
    };
    auto discard_after_verified_rollback = [&]() {
        std::error_code rm_ec;
        std::filesystem::remove(staged_abs, rm_ec);
        if (!remove_metadata_tree(jpath) || std::filesystem::exists(jpath)) {
            res.recovery_required = true;
            res.error += " (rollback verified but journal.json remains)";
        }
    };
    auto journal_has_phase = [&](JournalPhase expected) -> bool {
        TransactionJournal on_disk;
        std::string read_err;
        return read_journal_strict(jpath, self_nro_rel_path_, on_disk, read_err) &&
               on_disk.phase == expected;
    };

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
            if (file_matches_sha256(target_abs, orig_sha256)) {
                std::filesystem::remove(jpath, ec);
                res.error = "Failed backing up existing NRO: " + bk_err;
            } else {
                res.recovery_required = true;
                res.rollback = RollbackOutcome::Failed;
                res.error = "Failed backing up existing NRO and target is no longer the original: " + bk_err;
            }
            return res;
        }
    }

    crash_process_if_stage("install_after_backup", backup_abs);

    if (fault == InstallFaultPoint::AfterBackupBeforePromotingJournal) {
        res.recovery_required = true;
        res.error = "Simulated crash after backup before Promoting journal";
        return res;
    }

    j.phase = JournalPhase::Promoting;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        std::string pred_err;
        if (journal_has_phase(JournalPhase::Promoting) &&
            discard_metadata_predecessor(jpath, pred_err)) {
            // The new phase is committed. A leftover predecessor was removed.
        } else if (journal_has_phase(JournalPhase::Promoting)) {
            res.recovery_required = true;
            res.error = "Promoting journal committed but predecessor remains: " + pred_err;
            return res;
        } else {
            if (!rollback_verified(j_err)) {
                return res;
            }
            discard_after_verified_rollback();
            if (!res.recovery_required) {
                res.error = j_err;
            }
            return res;
        }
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
        if (!rollback_verified("Failed promoting staged NRO: " + mv_err)) {
            return res;
        }
        discard_after_verified_rollback();
        if (!res.recovery_required) {
            res.error = "Failed promoting staged NRO: " + mv_err;
        }
        return res;
    }

    crash_process_if_stage("install_after_promote", target_abs);

    if (fault == InstallFaultPoint::AfterPromoteBeforePromotedJournal) {
        res.recovery_required = true;
        res.error = "Simulated crash after target promotion before Promoted journal";
        return res;
    }

    j.phase = JournalPhase::Promoted;
    if (!write_journal(jpath, j, j_err, fs_fault_hook)) {
        std::string pred_err;
        if (!(journal_has_phase(JournalPhase::Promoted) &&
              discard_metadata_predecessor(jpath, pred_err))) {
            res.recovery_required = true;
            res.error = journal_has_phase(JournalPhase::Promoted)
                ? ("Promoted journal committed but predecessor remains: " + pred_err)
                : ("Target promoted, but journal update failed (backup preserved): " + j_err);
            return res;
        }
    }

    if (fault == InstallFaultPoint::AfterPromotedBeforeStateSave) {
        res.recovery_required = true;
        res.error = "Simulated crash after Promoted journal before state.json save";
        return res;
    }

    std::string state_err;
    if (!persist_state_record(j, sdmc_root_, &state, &state_path, state_err)) {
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
        std::string pred_err;
        if (!(journal_has_phase(JournalPhase::Committed) &&
              discard_metadata_predecessor(jpath, pred_err))) {
            res.recovery_required = true;
            res.error = journal_has_phase(JournalPhase::Committed)
                ? ("Committed journal committed but predecessor remains: " + pred_err)
                : ("State saved, but Committed journal write failed: " + j_err);
            return res;
        }
    }

    if (fault == InstallFaultPoint::AfterCommittedBeforeCleanup) {
        res.recovery_required = true;
        res.error = "Simulated crash after Committed journal before cleanup";
        return res;
    }

    crash_process_if_stage("install_during_cleanup", jpath);

    if (orig_exists && fs_fault_hook && !fs_fault_hook("cleanup_backup")) {
        res.recovery_required = true;
        res.error = "Cleanup failed removing backup; committed journal retained";
        return res;
    }

    auto remove_committed_artifact = [&](const std::filesystem::path& artifact, const char* label) -> bool {
        std::error_code rm_ec;
        if (!std::filesystem::exists(artifact, rm_ec)) {
            if (rm_ec) {
                res.recovery_required = true;
                res.error = std::string("Cleanup failed probing ") + label + ": " + rm_ec.message() +
                            "; committed journal retained";
                return false;
            }
            return true;
        }
        std::filesystem::remove(artifact, rm_ec);
        if (rm_ec || std::filesystem::exists(artifact)) {
            res.recovery_required = true;
            res.error = std::string("Cleanup failed removing ") + label +
                        (rm_ec ? (": " + rm_ec.message()) : "") +
                        "; committed journal retained";
            return false;
        }
        return true;
    };
    if (orig_exists && !remove_committed_artifact(backup_abs, "backup")) {
        return res;
    }
    if (!remove_committed_artifact(staged_abs, "staged file")) {
        return res;
    }
    if (!remove_metadata_tree(jpath) || std::filesystem::exists(jpath) ||
        metadata_sidecar_exists(jpath)) {
        res.recovery_required = true;
        res.error = "Cleanup failed removing journal.json";
        return res;
    }

    res.ok = true;
    res.installed_sha256 = actual_sha256;
    return res;
}

} // namespace kaiupdater
