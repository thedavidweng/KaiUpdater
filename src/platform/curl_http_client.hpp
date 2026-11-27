#pragma once

#include <atomic>
#include <mutex>

#include <curl/curl.h>

#include "kaiupdater/http_client.hpp"

namespace kaiupdater {

/// Switch 2 libcurl HTTP client enforcing TLS certificate verification via Horizon ssl service.
class CurlHttpClient final : public HttpClient {
public:
    CurlHttpClient() = default;
    ~CurlHttpClient() override;

    bool init();
    void shutdown();

    /// Resets shared DNS cache after sleep/wake or network change.
    void reset_network_state();

    HttpResponse get(const HttpRequest& req,
                     const std::atomic<bool>* cancel_flag = nullptr) override;

    bool download_to_file(const HttpRequest& req,
                          const std::filesystem::path& dest_part_path,
                          DownloadProgressFn progress_cb,
                          const std::atomic<bool>* cancel_flag,
                          HttpResponse& out_response) override;

private:
    CURLSH* create_share();
    void apply_common_opts(CURL* curl, const HttpRequest& req, struct curl_slist*& out_headers);

    bool initialized_ = false;
    std::mutex share_mutex_;
    CURLSH* share_ = nullptr;
    std::atomic<bool> fresh_connect_pending_{false};
    std::recursive_mutex lock_array_[CURL_LOCK_DATA_LAST];
};

} // namespace kaiupdater
