#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "kaiupdater/asset_matcher.hpp"
#include "kaiupdater/http_client.hpp"
#include "kaiupdater/repo_config.hpp"

namespace kaiupdater {

struct ReleaseMetadata {
    std::uint64_t id = 0;
    std::string tag_name;
    std::string name;
    std::string body;
    bool prerelease = false;
    bool draft = false;
    std::string published_at;
    std::vector<ReleaseAsset> assets;
};

struct CachedReleaseEntry {
    std::string cache_key;
    std::string etag;
    std::string last_modified;
    std::uint64_t checked_at = 0;
    ReleaseMetadata release;
};

struct RateLimitInfo {
    std::int64_t limit = -1;
    std::int64_t remaining = -1;
    std::uint64_t reset_epoch = 0;
    std::uint64_t retry_after_sec = 0;
    std::uint64_t cooldown_until_epoch = 0;
};

class ReleaseCacheStore {
public:
    bool load(const std::filesystem::path& path, std::string& out_error);
    bool save(const std::filesystem::path& path, std::string& out_error) const;

    std::optional<CachedReleaseEntry> find(const std::string& cache_key) const;
    void upsert(CachedReleaseEntry entry);

    const RateLimitInfo& rate_limit() const { return rate_limit_; }
    void set_rate_limit(const RateLimitInfo& info) { rate_limit_ = info; }

private:
    RateLimitInfo rate_limit_;
    std::unordered_map<std::string, CachedReleaseEntry> entries_;
};

enum class ReleaseFetchStatus {
    Ok,
    NotModifiedFromCache,
    RateLimited,
    Cancelled,
    Error,
};

enum class ReleaseFreshness {
    Fresh,
    ValidatedNotModified,
    StaleCache,
    StaleOnRateLimit,
};

struct ReleaseFetchResult {
    ReleaseFetchStatus status = ReleaseFetchStatus::Error;
    ReleaseFreshness freshness = ReleaseFreshness::Fresh;
    bool from_cache = false;
    std::optional<ReleaseMetadata> release;
    RateLimitInfo rate_limit;
    std::string error;
};

class GitHubClient {
public:
    explicit GitHubClient(HttpClient& http);

    static std::string make_cache_key(const RepositoryEntry& entry);
    static std::string make_release_url(const RepositoryEntry& entry);
    static bool is_trusted_api_url(std::string_view url);

    ReleaseFetchResult fetch_release(const RepositoryEntry& entry,
                                     const AppConfig& config,
                                     ReleaseCacheStore& cache,
                                     std::uint64_t now_epoch,
                                     bool force_refresh = false,
                                     const std::atomic<bool>* cancel_flag = nullptr);

    bool download_text(const std::string& url,
                       const AppConfig& config,
                       std::size_t max_bytes,
                       const std::atomic<bool>* cancel_flag,
                       std::string& out_text,
                       std::string& out_error);

    bool download_asset(const std::string& url,
                        const AppConfig& config,
                        const std::filesystem::path& dest_part_path,
                        std::uint64_t expected_size,
                        DownloadProgressFn progress_cb,
                        const std::atomic<bool>* cancel_flag,
                        std::string& out_error);

private:
    HttpClient& http_;
};

} // namespace kaiupdater
