#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace kaiupdater {

struct SemVer {
    std::uint64_t major = 0;
    std::uint64_t minor = 0;
    std::uint64_t patch = 0;
    std::vector<std::string> prerelease;

    bool is_prerelease() const { return !prerelease.empty(); }
};

enum class VersionComparison {
    Equal,
    RemoteNewer,
    LocalNewer,
    Unknown,
};

/// Strips leading 'v'/'V', '+build' metadata, and known trailing platform suffixes (-ns2, -switch2).
std::string normalize_version_string(std::string_view raw);

/// Parses a normalized major.minor[.patch][-prerelease] version.
/// Rejects single numbers (e.g. "20261127") and non-numeric tags as nullopt.
std::optional<SemVer> parse_semver(std::string_view raw);

/// Standard SemVer 2.0.0 comparison (<0 if a<b, 0 if a==b, >0 if a>b).
int compare_semver(const SemVer& a, const SemVer& b);

/// Compares local and remote version strings safely without guessing on unparseable tags.
VersionComparison compare_versions(std::string_view local_ver, std::string_view remote_tag);

} // namespace kaiupdater
