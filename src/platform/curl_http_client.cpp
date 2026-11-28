#include "curl_http_client.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>

#include "kaiupdater/fs_utils.hpp"
#include "kaiupdater/github_client.hpp"

namespace kaiupdater {

namespace {

void curl_lock_cb(CURL*, curl_lock_data data, curl_lock_access, void* userptr) {
    auto* locks = static_cast<std::recursive_mutex*>(userptr);
    locks[data].lock();
}

void curl_unlock_cb(CURL*, curl_lock_data data, void* userptr) {
    auto* locks = static_cast<std::recursive_mutex*>(userptr);
    locks[data].unlock();
}

struct MemoryWriteCtx {
    std::string* body = nullptr;
    std::size_t max_bytes = 0;
    const std::atomic<bool>* cancel_flag = nullptr;
    bool overflow = false;
    bool cancelled = false;
};

struct FileWriteCtx {
    std::FILE* fp = nullptr;
    std::size_t written = 0;
    std::size_t max_bytes = 0;
    const std::atomic<bool>* cancel_flag = nullptr;
    bool overflow = false;
    bool cancelled = false;
    bool io_error = false;
};

struct ProgressCtx {
    DownloadProgressFn cb;
    const std::atomic<bool>* cancel_flag = nullptr;
    bool cancelled = false;
};

std::size_t write_memory_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* ctx = static_cast<MemoryWriteCtx*>(userdata);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        ctx->cancelled = true;
        return 0;
    }
    const std::size_t total = size * nmemb;
    if (ctx->body->size() + total > ctx->max_bytes) {
        ctx->overflow = true;
        return 0;
    }
    ctx->body->append(ptr, total);
    return total;
}

std::size_t write_file_cb(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    auto* ctx = static_cast<FileWriteCtx*>(userdata);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        ctx->cancelled = true;
        return 0;
    }
    const std::size_t total = size * nmemb;
    if (ctx->written + total > ctx->max_bytes) {
        ctx->overflow = true;
        return 0;
    }
    if (total > 0 && std::fwrite(ptr, 1, total, ctx->fp) != total) {
        ctx->io_error = true;
        return 0;
    }
    ctx->written += total;
    return total;
}

std::size_t header_cb(char* buffer, std::size_t size, std::size_t nitems, void* userdata) {
    auto* headers = static_cast<std::vector<HttpHeader>*>(userdata);
    const std::size_t total = size * nitems;
    std::string_view line(buffer, total);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }
    const std::size_t colon = line.find(':');
    if (colon != std::string_view::npos && colon > 0) {
        std::string_view name = line.substr(0, colon);
        std::string_view val = line.substr(colon + 1);
        while (!val.empty() && (val.front() == ' ' || val.front() == '\t')) {
            val.remove_prefix(1);
        }
        headers->push_back({std::string(name), std::string(val)});
    }
    return total;
}

int xferinfo_cb(void* userdata, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<ProgressCtx*>(userdata);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        ctx->cancelled = true;
        return 1;
    }
    if (ctx->cb) {
        const std::uint64_t now_u = dlnow > 0 ? static_cast<std::uint64_t>(dlnow) : 0;
        const std::uint64_t tot_u = dltotal > 0 ? static_cast<std::uint64_t>(dltotal) : 0;
        if (!ctx->cb(now_u, tot_u)) {
            ctx->cancelled = true;
            return 1;
        }
    }
    return 0;
}

} // namespace

CurlHttpClient::ShareHolder::~ShareHolder() {
    if (handle) {
        curl_share_cleanup(handle);
        handle = nullptr;
    }
}

CurlHttpClient::~CurlHttpClient() {
    shutdown();
}

std::shared_ptr<CurlHttpClient::ShareHolder> CurlHttpClient::create_share() {
    auto holder = std::make_shared<ShareHolder>();
    holder->handle = curl_share_init();
    if (!holder->handle) return nullptr;
    curl_share_setopt(holder->handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(holder->handle, CURLSHOPT_LOCKFUNC, curl_lock_cb);
    curl_share_setopt(holder->handle, CURLSHOPT_UNLOCKFUNC, curl_unlock_cb);
    curl_share_setopt(holder->handle, CURLSHOPT_USERDATA, holder->lock_array);
    return holder;
}

bool CurlHttpClient::init() {
    if (initialized_) return true;
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(share_mutex_);
        share_ = create_share();
    }
    initialized_ = true;
    return true;
}

void CurlHttpClient::shutdown() {
    if (!initialized_) return;
    {
        std::lock_guard<std::mutex> lock(share_mutex_);
        share_.reset();
    }
    curl_global_cleanup();
    initialized_ = false;
}

void CurlHttpClient::reset_network_state() {
    std::lock_guard<std::mutex> lock(share_mutex_);
    if (!initialized_) return;
    share_ = create_share();
    fresh_connect_pending_.store(true, std::memory_order_relaxed);
}

std::shared_ptr<CurlHttpClient::ShareHolder> CurlHttpClient::apply_common_opts(
    CURL* curl, const HttpRequest& req, struct curl_slist*& out_headers) {
    curl_easy_setopt(curl, CURLOPT_URL, req.url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
    // Keep credentials strictly confined to the initial trusted origin.
    curl_easy_setopt(curl, CURLOPT_UNRESTRICTED_AUTH, 0L);
    // Strict TLS certificate verification via Horizon ssl service.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(req.timeout_sec));
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    std::shared_ptr<ShareHolder> held_share;
    {
        std::lock_guard<std::mutex> lock(share_mutex_);
        held_share = share_;
    }
    if (held_share && held_share->handle) {
        curl_easy_setopt(curl, CURLOPT_SHARE, held_share->handle);
    }
    if (fresh_connect_pending_.exchange(false, std::memory_order_relaxed)) {
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
        curl_easy_setopt(curl, CURLOPT_FORBID_REUSE, 1L);
    }

    for (const auto& h : req.headers) {
        const std::string line = h.name + ": " + h.value;
        out_headers = curl_slist_append(out_headers, line.c_str());
    }
    if (!req.bearer_token.empty() && GitHubClient::is_trusted_api_url(req.url)) {
        const std::string auth = "Authorization: Bearer " + req.bearer_token;
        out_headers = curl_slist_append(out_headers, auth.c_str());
    }
    if (out_headers) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, out_headers);
    }
    return held_share;
}

HttpResponse CurlHttpClient::get(const HttpRequest& req, const std::atomic<bool>* cancel_flag) {
    HttpResponse resp;
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        resp.cancelled = true;
        return resp;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        resp.error = "curl_easy_init failed";
        return resp;
    }

    struct curl_slist* headers = nullptr;
    auto held_share = apply_common_opts(curl, req, headers);

    MemoryWriteCtx write_ctx{&resp.body, req.max_bytes, cancel_flag, false, false};
    ProgressCtx prog_ctx{nullptr, cancel_flag, false};

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_memory_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &write_ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &resp.headers);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &prog_ctx);

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &resp.status_code);

    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    held_share.reset();

    if (write_ctx.cancelled || prog_ctx.cancelled) {
        resp.cancelled = true;
        resp.body.clear();
        resp.error = "Request cancelled";
        return resp;
    }
    if (write_ctx.overflow) {
        resp.status_code = 0;
        resp.body.clear();
        resp.error = "Response exceeded maximum allowed size";
        return resp;
    }
    if (rc != CURLE_OK) {
        resp.status_code = 0;
        resp.body.clear();
        resp.error = curl_easy_strerror(rc);
        return resp;
    }
    return resp;
}

bool CurlHttpClient::download_to_file(const HttpRequest& req,
                                      const std::filesystem::path& dest_part_path,
                                      DownloadProgressFn progress_cb,
                                      const std::atomic<bool>* cancel_flag,
                                      HttpResponse& out_response) {
    out_response = HttpResponse{};
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        out_response.cancelled = true;
        return false;
    }

    std::error_code ec;
    if (dest_part_path.has_parent_path()) {
        std::filesystem::create_directories(dest_part_path.parent_path(), ec);
    }

    std::FILE* fp = std::fopen(dest_part_path.string().c_str(), "wb");
    if (!fp) {
        out_response.error = "Failed opening staging file for download";
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(fp);
        std::filesystem::remove(dest_part_path, ec);
        out_response.error = "curl_easy_init failed";
        return false;
    }

    struct curl_slist* headers = nullptr;
    auto held_share = apply_common_opts(curl, req, headers);

    FileWriteCtx write_ctx{fp, 0, req.max_bytes, cancel_flag, false, false, false};
    ProgressCtx prog_ctx{std::move(progress_cb), cancel_flag, false};

    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_file_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &write_ctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &out_response.headers);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xferinfo_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &prog_ctx);

    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &out_response.status_code);

    const bool flush_ok = (std::fflush(fp) == 0);
    const bool close_ok = (std::fclose(fp) == 0);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    held_share.reset();

    if (write_ctx.cancelled || prog_ctx.cancelled) {
        std::filesystem::remove(dest_part_path, ec);
        out_response.cancelled = true;
        out_response.error = "Download cancelled";
        return false;
    }
    if (write_ctx.overflow) {
        std::filesystem::remove(dest_part_path, ec);
        out_response.error = "Download exceeded maximum allowed size";
        return false;
    }
    if (write_ctx.io_error || !flush_ok || !close_ok) {
        std::filesystem::remove(dest_part_path, ec);
        out_response.error = "Filesystem flush/close error while downloading";
        return false;
    }
    if (rc != CURLE_OK) {
        std::filesystem::remove(dest_part_path, ec);
        out_response.error = curl_easy_strerror(rc);
        return false;
    }
    return true;
}

} // namespace kaiupdater
