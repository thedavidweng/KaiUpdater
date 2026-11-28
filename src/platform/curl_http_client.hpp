#pragma once

#include <atomic>
#include <memory>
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

    /// Replaces the shared DNS cache safely without freeing a CURLSH* held by an active handle.
    void reset_network_state() override;

    HttpResponse get(const HttpRequest& req,
                     const std::atomic<bool>* cancel_flag = nullptr) override;

    bool download_to_file(const HttpRequest& req,
                          const std::filesystem::path& dest_part_path,
                          DownloadProgressFn progress_cb,
                          const std::atomic<bool>* cancel_flag,
                          HttpResponse& out_response) override;

private:
    struct ShareHolder {
        CURLSH* handle = nullptr;
        std::recursive_mutex lock_array[CURL_LOCK_DATA_LAST];
        ~ShareHolder();
    };

    std::shared_ptr<ShareHolder> create_share();
    std::shared_ptr<ShareHolder> apply_common_opts(CURL* curl,
                                                   const HttpRequest& req,
                                                   struct curl_slist*& out_headers);

    bool initialized_ = false;
    std::mutex share_mutex_;
    std::shared_ptr<ShareHolder> share_;
    std::atomic<bool> fresh_connect_pending_{false};
};

} // namespace kaiupdater
