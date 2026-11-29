#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace kaiupdater {

struct HttpHeader {
    std::string name;
    std::string value;
};

inline void append_http_response_header_line(std::vector<HttpHeader>& headers,
                                             std::string_view line) {
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    if (line.size() >= 5 &&
        (line[0] == 'H' || line[0] == 'h') && (line[1] == 'T' || line[1] == 't') &&
        (line[2] == 'T' || line[2] == 't') && (line[3] == 'P' || line[3] == 'p') && line[4] == '/') {
        headers.clear();
        return;
    }
    const auto colon = line.find(':');
    if (colon == 0 || colon == std::string_view::npos) return;

    auto value = line.substr(colon + 1);
    const auto start = value.find_first_not_of(" \t");
    if (start == std::string_view::npos) {
        value = {};
    } else {
        value = value.substr(start, value.find_last_not_of(" \t") - start + 1);
    }
    headers.push_back({std::string(line.substr(0, colon)), std::string(value)});
}

struct HttpRequest {
    std::string url;
    std::vector<HttpHeader> headers;
    std::string bearer_token;
    std::uint32_t timeout_sec = 20;
    std::size_t max_bytes = 2u * 1024u * 1024u;
};

struct HttpResponse {
    long status_code = 0;
    std::vector<HttpHeader> headers;
    std::string body;
    bool cancelled = false;
    std::string error;

    std::string header_value(std::string_view key) const;
};

/// Returns false to cancel an in-flight download.
using DownloadProgressFn = std::function<bool(std::uint64_t downloaded, std::uint64_t total)>;

class HttpClient {
public:
    virtual ~HttpClient() = default;

    virtual HttpResponse get(const HttpRequest& req,
                             const std::atomic<bool>* cancel_flag = nullptr) = 0;

    virtual bool download_to_file(const HttpRequest& req,
                                  const std::filesystem::path& dest_part_path,
                                  DownloadProgressFn progress_cb,
                                  const std::atomic<bool>* cancel_flag,
                                  HttpResponse& out_response) = 0;

    virtual void reset_network_state() {}
};

} // namespace kaiupdater
