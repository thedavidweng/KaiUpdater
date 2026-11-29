#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "kaiupdater/http_client.hpp"

namespace kaiupdater {

inline constexpr std::string_view kOfficialCatalogUrl =
    "https://thedavidweng.github.io/KaiUpdater/v1/catalog.json";
inline constexpr std::uint64_t kCatalogRefreshCadenceSec = 6u * 3600u;
inline constexpr std::uint64_t kMaxBatchFreshnessAgeSec = 72u * 3600u;
inline constexpr std::uint64_t kMaxClockSkewToleranceSec = 300u;

enum class CatalogChannel { Stable, Prerelease, Rolling };
enum class CatalogInstallType { Nro, SingleNroZip };

struct CatalogIdentityAlias {
    std::string normalized_title;
    std::string normalized_author;
};

struct CatalogAsset {
    std::uint64_t id = 0;
    std::string name;
    std::string download_url;
    std::uint64_t size = 0;
    std::string sha256;
    std::uint64_t updated_at_epoch = 0;
    bool upstream_digest_verified = false;
};

struct CatalogZipNro {
    std::string member_path;
    std::uint64_t size = 0;
    std::string sha256;
};

struct CatalogPackageRecord {
    std::string package_id;
    std::uint64_t github_repo_id = 0;
    std::string repo_slug;
    std::string canonical_repo_url;
    std::string title;
    std::string author;
    std::string normalized_title;
    std::string normalized_author;
    std::string nacp_version;
    std::uint64_t nacp_lang_slot = 0;
    std::uint64_t release_id = 0;
    std::string release_tag;
    std::string release_title;
    std::uint64_t published_at_epoch = 0;
    CatalogChannel channel = CatalogChannel::Stable;
    CatalogInstallType install_type = CatalogInstallType::Nro;
    std::string platform;
    std::uint64_t oun0_version = 0;
    std::uint64_t abi_revision = 0;
    std::string default_target_rel;
    std::vector<CatalogIdentityAlias> identity_aliases;
    CatalogAsset asset;
    std::optional<CatalogZipNro> zip_nro;
    std::uint64_t last_verified_at_epoch = 0;
};

enum class KaihenLayout { FlatLegacy, SdcardPrefixed };

struct KaihenReleaseFingerprint {
    std::string tag;
    std::uint64_t published_at_epoch = 0;
    KaihenLayout layout = KaihenLayout::FlatLegacy;
    std::map<std::string, std::string> required_files;
    std::map<std::string, std::string> optional_files;
};

struct KaihenMetadata {
    std::string repo_slug;
    std::uint64_t github_repo_id = 0;
    std::string canonical_repo_url;
    std::vector<KaihenReleaseFingerprint> releases;
};

struct CatalogSnapshot {
    std::uint64_t schema_version = 0;
    std::uint64_t generated_at_epoch = 0;
    std::vector<CatalogPackageRecord> packages;
    KaihenMetadata kaihen;
};

std::string_view embedded_catalog_json_bytes();
bool parse_rfc3339_utc_epoch(std::string_view text, std::uint64_t& out_epoch);
std::optional<std::uint64_t> parse_http_date_epoch(std::string_view text);
bool parse_and_validate_catalog_json(std::string_view json,
                                     CatalogSnapshot& out_snapshot,
                                     std::string& out_error);

enum class CatalogSnapshotSource { Embedded, Cached, Online };
enum class CatalogRefreshStatus {
    Updated, NotModified, NetworkError, HttpError, ValidationFailed, CacheWriteFailed,
};

struct CatalogRefreshResult {
    CatalogRefreshStatus status;
    std::string error;
};

class CatalogClient {
public:
    using MonotonicClock = std::function<std::uint64_t()>;

    explicit CatalogClient(HttpClient& http,
                           std::filesystem::path config_dir = "sdmc:/config/kaiupdater",
                           std::string_view url = kOfficialCatalogUrl,
                           MonotonicClock monotonic_clock = {});

    bool load_best_available_snapshot();
    const std::optional<CatalogSnapshot>& snapshot() const { return snapshot_; }
    std::optional<CatalogSnapshotSource> snapshot_source() const { return source_; }

    CatalogRefreshResult refresh_catalog(const std::atomic<bool>* cancel_flag = nullptr);
    std::optional<std::uint64_t> server_now_epoch() const;
    bool is_catalog_fresh_for_batch() const;
    bool is_package_fresh_for_batch(const CatalogPackageRecord& package) const;
    bool should_auto_refresh(std::uint64_t mono_now) const;

private:
    struct ClockSync {
        std::uint64_t server_now;
        std::uint64_t monotonic;
    };

    HttpClient& http_;
    std::filesystem::path catalog_path_;
    std::filesystem::path meta_path_;
    std::string catalog_url_;
    MonotonicClock monotonic_clock_;
    std::optional<CatalogSnapshot> snapshot_;
    std::optional<CatalogSnapshotSource> source_;
    std::string cache_digest_;
    std::string etag_;
    std::optional<ClockSync> clock_sync_;
};

} // namespace kaiupdater
