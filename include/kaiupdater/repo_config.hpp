#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace kaiupdater {

enum class PackageType {
    Nro,
    Zip,
};

struct RepositoryEntry {
    std::string id; // Canonical SD-relative target key
    std::string name;
    std::string repo;         // "owner/repo"
    std::string asset;        // exact filename or glob (*, ?)
    PackageType type = PackageType::Nro;
    std::string target;       // configured target path for Nro (e.g. "sdmc:/switch/App/App.nro")
    std::string extract_to;   // v0.2.0 Zip root
    std::string version_nro;  // v0.2.0 Zip NACP version source
    bool prerelease = false;
    std::string sha256_asset; // optional checksum manifest asset name (e.g. "SHA256SUMS")

    std::string pinned_tag;
    std::string package_id;
    std::uint64_t github_repo_id = 0;
    std::string canonical_target_rel; // SD-relative normalized path (e.g. "switch/App/App.nro")
};

struct AppConfig {
    std::string github_token;
    std::uint32_t request_timeout_sec = 20;
    std::uint32_t download_timeout_sec = 300;
};

/// Validates "owner/repo" format strictly.
bool is_valid_github_repo(std::string_view repo);
bool is_eligible_repo(std::string_view repo);
bool is_eligible_component(std::string_view path);

struct GitHubSource {
    std::string repo_slug;
    std::string pinned_tag;
};
bool is_valid_release_tag(std::string_view tag);
std::optional<GitHubSource> parse_github_source(std::string_view input);

/// Normalizes a configured path ("sdmc:/switch/App/App.nro" or "/switch/App/App.nro")
/// into a clean relative path ("switch/App/App.nro"). Rejects non-sdmc schemes,
/// ".." traversal, empty paths, and backslashes.
std::optional<std::string> normalize_sdmc_relative_path(std::string_view raw_path);

/// Maps a canonical SD-relative path to a filesystem path under `sdmc_root`.
std::filesystem::path resolve_sdmc_path(std::string_view canonical_rel,
                                        const std::filesystem::path& sdmc_root);

/// Rejects symbolic links between the SD root and a destination within it.
bool has_safe_sdmc_path(const std::filesystem::path& path, const std::filesystem::path& root);

/// Returns true if `raw_or_rel_path` targets a Protected Path (kaihen, atmosphere,
/// bootloader, hbmenu.nro, system schemes, or self_nro_rel_path).
bool is_protected_path(std::string_view raw_or_rel_path,
                       std::string_view self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro");

/// Returns true iff `raw_or_rel_path` is an authorized v0.1.0 NRO destination:
/// normalized under "switch/", ending with ".nro", and not a Protected Path.
bool is_authorized_v1_nro_target(std::string_view raw_or_rel_path,
                                 std::string_view self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro");

bool parse_repos_json(std::string_view json,
                      std::vector<RepositoryEntry>& out_entries,
                      std::string& out_error);

bool load_repos_json(const std::filesystem::path& path,
                     std::vector<RepositoryEntry>& out_entries,
                     std::string& out_error);

bool parse_app_config_json(std::string_view json,
                           AppConfig& out_config,
                           std::string& out_error);

bool load_app_config_json(const std::filesystem::path& path,
                          AppConfig& out_config,
                          std::string& out_error);

} // namespace kaiupdater
