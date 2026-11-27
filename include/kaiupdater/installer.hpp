#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

#include "kaiupdater/github_client.hpp"
#include "kaiupdater/install_state.hpp"
#include "kaiupdater/update_planner.hpp"

namespace kaiupdater {

enum class JournalPhase {
    Staged,
    BackedUp,
    Committed,
};

struct TransactionJournal {
    JournalPhase phase = JournalPhase::Staged;
    std::string repo_id;
    std::string target_rel;
    std::string staged_rel;
    std::string backup_rel;
    std::string expected_sha256;
};

enum class InstallFaultPoint {
    None,
    AfterBackupBeforePromote,
    AfterPromoteBeforeJournalCommit,
};

struct InstallResult {
    bool ok = false;
    bool cancelled = false;
    bool rolled_back = false;
    std::string installed_sha256;
    std::string error;
};

class TransactionInstaller {
public:
    explicit TransactionInstaller(std::filesystem::path sdmc_root,
                                  std::string self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro");

    /// Inspects config/kaiupdater/journal.json and recovers any incomplete transaction.
    bool recover_pending_transactions(std::string& out_summary, std::string& out_error);

    /// Downloads, verifies, backs up, journals, and commits a single-NRO install/update.
    InstallResult install_nro(const ManagedAppStatus& app,
                              GitHubClient& gh,
                              const AppConfig& config,
                              InstallStateStore& state,
                              const std::filesystem::path& state_path,
                              DownloadProgressFn progress_cb,
                              const std::atomic<bool>* cancel_flag,
                              std::uint64_t now_epoch,
                              InstallFaultPoint fault = InstallFaultPoint::None);

    std::filesystem::path journal_path() const;
    std::filesystem::path tmp_dir() const;

private:
    std::filesystem::path sdmc_root_;
    std::string self_nro_rel_path_;
};

} // namespace kaiupdater
