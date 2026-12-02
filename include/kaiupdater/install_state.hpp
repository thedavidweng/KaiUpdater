#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/repo_config.hpp"

namespace kaiupdater {

struct InstallationRecord {
    std::string repo;
    std::string target_path; // SD-relative path
    std::uint64_t release_id = 0;
    std::string release_tag;
    std::uint64_t asset_id = 0;
    std::string asset_name;
    std::vector<std::string> installed_paths;
    std::string installed_sha256;
    std::uint64_t installed_at = 0;
    std::string canonical_target_rel{};
    std::string package_id{};
    std::uint64_t github_repo_id = 0;
    std::string nacp_version{};
};

class InstallStateStore {
public:
    bool load(const std::filesystem::path& path, std::string& out_error);
    bool save(const std::filesystem::path& path, std::string& out_error) const;

    std::optional<InstallationRecord> find(const std::string& canonical_target_rel,
                                           bool allow_case_fold = false) const;
    void upsert(InstallationRecord record, bool replace_case_equivalent = false);
    void remove(const std::string& canonical_target_rel, bool remove_case_equivalent = false);
    /// Copies records from `other` that this store does not already contain.
    void merge_missing_from(const InstallStateStore& other);

    bool needs_migration() const { return needs_migration_; }
    std::size_t size() const { return records_.size(); }

private:
    std::unordered_map<std::string, InstallationRecord> records_;
    bool needs_migration_ = false;
};

struct LocalInventoryItem {
    RepositoryEntry entry;
    bool installed = false;
    bool state_valid = false;
    bool state_invalidated_externally = false;
    std::string disk_sha256;
    NroMetadata nro;
    std::optional<InstallationRecord> record;
    std::string effective_local_version;
};

/// Inspects on-disk target files for each RepositoryEntry, verifies hashes against
/// `state`, invalidates stale records on external modification, and falls back to NACP.
std::vector<LocalInventoryItem> inspect_local_inventory(
    const std::vector<RepositoryEntry>& entries,
    InstallStateStore& state,
    const std::filesystem::path& sdmc_root,
    bool persist_invalidations = false);

} // namespace kaiupdater
