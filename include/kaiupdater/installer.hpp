#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/github_client.hpp"
#include "kaiupdater/install_state.hpp"
#include "kaiupdater/update_planner.hpp"
#include "kaiupdater/zip_nro_extractor.hpp"

namespace kaiupdater {

/// Encodes Contract 1 ZIP expectations into `ReleaseAsset::content_type`.
/// `sha256_digest` stays the downloaded archive hash. Empty arguments are omitted.
std::string single_nro_zip_content_type(std::string_view expected_member_path,
                                        std::string_view expected_extracted_nro_sha256);

/// 16-hex transaction id. `sequence`, `pid`, `nonce`, and `attempt` keep paths
/// unique across process restarts.
std::string make_transaction_id(std::string_view repo_id,
                                std::string_view target_rel,
                                std::uint64_t now_epoch,
                                std::uint64_t sequence,
                                std::uint64_t pid,
                                std::uint64_t nonce,
                                int attempt);

std::string transaction_stage_rel(std::string_view tx_id);
std::string transaction_backup_rel(std::string_view tx_id);

enum class JournalPhase {
    Prepared,
    Promoting,
    Promoted,
    Committed,
};

struct TransactionJournal {
    std::uint32_t schema_version = 2;
    std::string tx_id;
    JournalPhase phase = JournalPhase::Prepared;
    std::string package_id;
    std::uint64_t github_repo_id = 0;
    std::string nacp_version;
    std::string repo;
    std::string canonical_target_rel;
    std::string staged_rel;
    std::string backup_rel;
    bool original_existed = false;
    std::string original_sha256;
    std::string staged_sha256;
    std::uint64_t staged_size = 0;
    std::uint64_t release_id = 0;
    std::string release_tag;
    std::uint64_t asset_id = 0;
    std::string asset_name;
    std::uint64_t installed_at = 0;
};

enum class InstallFaultPoint {
    None,
    BeforePreparedJournal,
    AfterPreparedBeforeBackup,
    AfterBackupBeforePromotingJournal,
    AfterPromotingJournalBeforeMove,
    PromoteMoveFails,
    AfterPromoteBeforePromotedJournal,
    AfterPromotedBeforeStateSave,
    AfterStateSaveBeforeCommittedJournal,
    AfterCommittedBeforeCleanup,
};

enum class RecoveryStatus {
    Clean,
    Recovered,
    CorruptJournalPreserved,
    Failed,
};

struct RecoveryOutcome {
    RecoveryStatus status = RecoveryStatus::Clean;
    bool recovery_required = false;
    std::string summary;
    std::string error;
};

enum class RollbackOutcome {
    NotNeeded,
    Succeeded,
    Failed,
};

struct InstallResult {
    bool ok = false;
    bool cancelled = false;
    bool recovery_required = false;
    RollbackOutcome rollback = RollbackOutcome::NotNeeded;
    std::string installed_sha256;
    std::string error;
};

/// Contract 1 inputs read by `install_nro` when `package_type` is Zip.
/// `ReleaseAsset::sha256_digest` remains the downloaded archive hash.
struct InstallPlan {
    PackageType package_type = PackageType::Nro;
    bool is_single_nro_zip = false;
    std::string expected_zip_nro_member;
    std::string expected_extracted_nro_sha256;
    std::string expected_sha256;
};

using StorageQueryFn = std::function<bool(const std::filesystem::path&, std::uint64_t&, std::string&)>;

class TransactionInstaller {
public:
    explicit TransactionInstaller(std::filesystem::path sdmc_root,
                                  std::string self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro",
                                  StorageQueryFn storage_query = nullptr);

    /// True when journal or state recovery metadata is still on disk.
    bool has_unresolved_journal() const;

    /// Idempotent write-ahead recovery. Preserves corrupt/unsupported journals
    /// and never deletes backups until restoration or state commit succeeds.
    RecoveryOutcome recover_pending_transactions(InstallStateStore* state = nullptr,
                                                 const std::filesystem::path* state_path = nullptr);

    void set_install_plan(const InstallPlan& plan);
    const InstallPlan& install_plan() const { return install_plan_; }

    /// Downloads, verifies, checks SD space, revalidates target, journals write-ahead,
    /// backs up, promotes, persists state, and cleans up.
    /// When the plan or app package type is Zip, the download is extracted to a
    /// staged `.nro` and that NRO is committed. Existing NRO callers pass no plan.
    InstallResult install_nro(const ManagedAppStatus& app,
                              GitHubClient& gh,
                              const AppConfig& config,
                              InstallStateStore& state,
                              const std::filesystem::path& state_path,
                              DownloadProgressFn progress_cb,
                              const std::atomic<bool>* cancel_flag,
                              std::uint64_t now_epoch,
                              InstallFaultPoint fault = InstallFaultPoint::None,
                              const FsFaultHook& fs_fault_hook = nullptr);

    std::filesystem::path journal_path() const;
    std::filesystem::path tmp_dir() const;

private:
    std::filesystem::path sdmc_root_;
    std::string self_nro_rel_path_;
    StorageQueryFn storage_query_;
    std::atomic<std::uint64_t> tx_counter_{0};
    InstallPlan install_plan_{};
};

} // namespace kaiupdater
