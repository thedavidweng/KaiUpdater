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

/// Strict 2-or-3-part SemVer (with optional prerelease), pure numeric dotted
/// versions (2 to 6 components), validated 8-digit calendar dates, or free-form.
enum class VersionFamily {
    SemVer,
    DottedNumeric,
    CalendarDate,
    Unparsed,
};

/// Strips whitespace, a leading v/V before a digit, '+build' metadata, and
/// known trailing platform suffixes (-switch2, -ns2, -kaihen, -ounce, -switch,
/// -nx, _switch2, _ns2, _ounce). Build numbers that are not platform tokens stay.
std::string normalize_version_string(std::string_view raw);

/// Parses a normalized major.minor[.patch][-prerelease] version.
/// Rejects single numbers (e.g. "20261127") and non-numeric tags as nullopt.
std::optional<SemVer> parse_semver(std::string_view raw);

/// Standard SemVer 2.0.0 comparison (<0 if a<b, 0 if a==b, >0 if a>b).
int compare_semver(const SemVer& a, const SemVer& b);

/// Compares local and remote version strings. Equal only within one family:
/// dotted numeric / stable SemVer (trailing .0 is equal, prereleases sort
/// older), or a validated calendar date plus numeric revision. Incompatible
/// families, empty strings, and unparsed tags return Unknown. Never treats a
/// newer local version as an update.
VersionComparison compare_versions(std::string_view local_ver, std::string_view remote_tag);

enum class CatalogAppStatus {
    UpdateAvailable,             // "Update available"
    UpToDate,                    // "Up to date"
    InstalledNewer,              // "Installed newer"
    DifferentBuildReplacedAsset, // "Different build / replaced asset"
    VersionOrderUnknown,         // "Version order unknown"
    Unidentified,                // "Unidentified"
    ManualUpdate,                // "Manual update"
    SourceConfirmationRequired,  // "Source confirmation required"
    UnsupportedPackageOrAsset,   // "Unsupported package/asset"
    StaleMetadata,               // "Stale metadata"
    UpdateCheckFailed,           // "Update check failed"
};

const char* catalog_app_status_label(CatalogAppStatus status);

struct VersionBuildInput {
    std::string_view local_nacp_version;
    std::string_view remote_nacp_version;
    /// Used only when remote_nacp_version is empty and allow_tag_fallback is set.
    std::string_view fallback_remote_tag;
    std::string_view local_nro_sha256;
    std::string_view remote_nro_sha256;
    bool allow_tag_fallback = false;
};

struct VersionBuildEvaluation {
    VersionComparison version_cmp = VersionComparison::Unknown;
    CatalogAppStatus status = CatalogAppStatus::VersionOrderUnknown;
    bool used_unreliable_tag_hint = false;
    bool reinstall_latest_available = false;
    bool auto_batch_eligible = false;
};

/// Authoritative comparison of local NACP display_version against remote NACP
/// display_version (or an explicitly allowed uncataloged tag hint). Equal
/// versions with different SHA-256 never auto-update; they offer Reinstall Latest.
VersionBuildEvaluation evaluate_version_and_build(const VersionBuildInput& in);

} // namespace kaiupdater
