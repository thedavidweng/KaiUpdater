#include <cassert>
#include <filesystem>
#include <fstream>
#include <vector>

#include "kaiupdater/github_client.hpp"

namespace {

class MockHttpClient final : public kaiupdater::HttpClient {
public:
    std::vector<kaiupdater::HttpRequest> requests;
    kaiupdater::HttpResponse next_get;
    std::string file_payload;
    long file_status = 200;

    kaiupdater::HttpResponse get(const kaiupdater::HttpRequest& req,
                                 const std::atomic<bool>* cancel_flag) override {
        requests.push_back(req);
        if (cancel_flag && cancel_flag->load()) {
            kaiupdater::HttpResponse r;
            r.cancelled = true;
            return r;
        }
        return next_get;
    }

    bool download_to_file(const kaiupdater::HttpRequest& req,
                          const std::filesystem::path& dest_part_path,
                          kaiupdater::DownloadProgressFn progress_cb,
                          const std::atomic<bool>* cancel_flag,
                          kaiupdater::HttpResponse& out_response) override {
        requests.push_back(req);
        if (cancel_flag && cancel_flag->load()) {
            out_response.cancelled = true;
            return false;
        }
        if (progress_cb && !progress_cb(file_payload.size() / 2, file_payload.size())) {
            out_response.cancelled = true;
            return false;
        }
        std::filesystem::create_directories(dest_part_path.parent_path());
        std::ofstream ofs(dest_part_path, std::ios::binary);
        ofs.write(file_payload.data(), static_cast<std::streamsize>(file_payload.size()));
        out_response.status_code = file_status;
        return file_status >= 200 && file_status < 300;
    }
};

void test_etag_and_rate_limit() {
    MockHttpClient http;
    kaiupdater::GitHubClient gh(http);
    kaiupdater::ReleaseCacheStore cache;

    kaiupdater::RepositoryEntry entry;
    entry.name = "KaiLocale";
    entry.repo = "thedavidweng/kailocale";
    entry.asset = "KaiLocale.nro";
    entry.target = "sdmc:/switch/KaiLocale/KaiLocale.nro";
    entry.canonical_target_rel = "switch/KaiLocale/KaiLocale.nro";
    entry.id = entry.repo + "|" + entry.canonical_target_rel;

    kaiupdater::AppConfig cfg;
    cfg.github_token = "tok_test";

    http.next_get.status_code = 200;
    http.next_get.headers = {
        {"ETag", "\"abc123\""},
        {"Last-Modified", "Wed, 27 Nov 2026 00:00:00 GMT"},
        {"X-RateLimit-Limit", "5000"},
        {"X-RateLimit-Remaining", "4999"},
        {"X-RateLimit-Reset", "2000"},
    };
    http.next_get.body = R"({
      "id": 1001,
      "tag_name": "v0.1.1",
      "name": "v0.1.1",
      "body": "Notes",
      "prerelease": false,
      "draft": false,
      "published_at": "2026-11-27T00:00:00Z",
      "assets": [
        {
          "id": 55,
          "name": "KaiLocale.nro",
          "browser_download_url": "https://github.com/thedavidweng/kailocale/releases/download/v0.1.1/KaiLocale.nro",
          "size": 1234,
          "digest": "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        }
      ]
    })";

    const auto r1 = gh.fetch_release(entry, cfg, cache, 1000);
    assert(r1.status == kaiupdater::ReleaseFetchStatus::Ok);
    assert(!r1.from_cache);
    assert(r1.release.has_value() && r1.release->tag_name == "v0.1.1");
    assert(r1.release->assets.size() == 1);
    assert(r1.release->assets[0].sha256_digest ==
           "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(http.requests.back().bearer_token == "tok_test");

    // Second request sends If-None-Match and receives 304
    http.next_get.status_code = 304;
    http.next_get.body.clear();
    const auto r2 = gh.fetch_release(entry, cfg, cache, 1100);
    assert(r2.status == kaiupdater::ReleaseFetchStatus::NotModifiedFromCache);
    assert(r2.from_cache);
    assert(r2.release.has_value() && r2.release->tag_name == "v0.1.1");
    bool sent_inm = false;
    for (const auto& h : http.requests.back().headers) {
        if (h.name == "If-None-Match" && h.value == "\"abc123\"") sent_inm = true;
    }
    assert(sent_inm);

    // Rate limit exhaustion returns RateLimited + cached fallback without hitting network
    kaiupdater::RateLimitInfo rl = cache.rate_limit();
    rl.remaining = 0;
    rl.reset_epoch = 2000;
    cache.set_rate_limit(rl);
    const std::size_t req_count_before = http.requests.size();
    const auto r3 = gh.fetch_release(entry, cfg, cache, 1500);
    assert(r3.status == kaiupdater::ReleaseFetchStatus::RateLimited);
    assert(r3.from_cache && r3.release.has_value());
    assert(http.requests.size() == req_count_before);

    // Persist and reload cache.json
    const std::filesystem::path tmp = std::filesystem::temp_directory_path() / "kaiupdater_test_cache.json";
    std::string err;
    assert(cache.save(tmp, err));
    kaiupdater::ReleaseCacheStore reloaded;
    assert(reloaded.load(tmp, err));
    assert(reloaded.find(kaiupdater::GitHubClient::make_cache_key(entry)).has_value());
    std::filesystem::remove(tmp);
}

void test_prerelease_and_download() {
    MockHttpClient http;
    kaiupdater::GitHubClient gh(http);
    kaiupdater::ReleaseCacheStore cache;

    kaiupdater::RepositoryEntry entry;
    entry.name = "Beta";
    entry.repo = "owner/beta";
    entry.asset = "*.nro";
    entry.prerelease = true;
    entry.target = "sdmc:/switch/Beta/Beta.nro";
    entry.canonical_target_rel = "switch/Beta/Beta.nro";

    http.next_get.status_code = 200;
    http.next_get.body = R"([
      {"id": 1, "tag_name": "v2.0.0-draft", "draft": true, "prerelease": true, "assets": []},
      {"id": 2, "tag_name": "v2.0.0-rc.1", "draft": false, "prerelease": true, "assets": []}
    ])";
    const auto r = gh.fetch_release(entry, kaiupdater::AppConfig{}, cache, 100);
    assert(r.status == kaiupdater::ReleaseFetchStatus::Ok);
    assert(r.release->tag_name == "v2.0.0-rc.1");

    // Download size validation & cancellation
    const std::filesystem::path part = std::filesystem::temp_directory_path() / "kaiupdater_dl_test.part";
    std::filesystem::remove(part);
    http.file_payload = "12345";
    std::string err;
    assert(gh.download_asset("https://example/a.nro", kaiupdater::AppConfig{}, part, 5, nullptr, nullptr, err));
    assert(!gh.download_asset("https://example/a.nro", kaiupdater::AppConfig{}, part, 99, nullptr, nullptr, err));

    std::atomic<bool> cancel{true};
    assert(!gh.download_asset("https://example/a.nro", kaiupdater::AppConfig{}, part, 5, nullptr, &cancel, err));
    std::filesystem::remove(part);
}

} // namespace

int main() {
    test_etag_and_rate_limit();
    test_prerelease_and_download();
    return 0;
}
