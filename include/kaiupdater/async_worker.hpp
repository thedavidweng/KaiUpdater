#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#include "kaiupdater/github_client.hpp"
#include "kaiupdater/http_client.hpp"
#include "kaiupdater/install_state.hpp"
#include "kaiupdater/installer.hpp"
#include "kaiupdater/platform_services.hpp"

namespace kaiupdater {

/// Background worker running GitHub API checks and staged NRO transactions off the render thread.
class AsyncWorker final : public WorkerBackend {
public:
    AsyncWorker(HttpClient& http,
                std::filesystem::path sdmc_root,
                IconDecoderFn icon_decoder = nullptr,
                std::string self_nro_rel_path = "switch/KaiUpdater/KaiUpdater.nro",
                std::function<std::uint64_t()> clock_fn = nullptr);
    ~AsyncWorker() override;

    void start_load_inventory() override;
    void start_check_all(bool force_refresh) override;
    void start_install_indices(std::vector<std::size_t> indices) override;
    void request_network_reset() override;
    void request_cancel() override;
    void shutdown() override;
    void poll_events(std::vector<WorkerEvent>& out_events) override;

private:
    struct Task {
        enum class Kind { LoadInventory, CheckAll, InstallIndices, ResetNetwork };
        Kind kind = Kind::LoadInventory;
        bool force_refresh = false;
        std::vector<std::size_t> indices;
    };

    void thread_loop();
    void push_event(WorkerEvent ev);
    std::uint64_t now_epoch() const;
    void handle_load_inventory();
    void handle_check_all(bool force_refresh);
    void handle_install_indices(const std::vector<std::size_t>& indices);

    HttpClient& http_;
    std::filesystem::path sdmc_root_;
    IconDecoderFn icon_decoder_;
    std::string self_nro_rel_path_;
    std::function<std::uint64_t()> clock_fn_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::queue<Task> tasks_;
    std::vector<WorkerEvent> events_;
    bool stop_ = false;
    bool shutdown_called_ = false;
    std::atomic<bool> cancel_requested_{false};
    std::thread thread_;

    // Worker-owned state (accessed strictly by worker thread)
    AppConfig config_;
    InstallStateStore state_;
    ReleaseCacheStore cache_;
    bool recovery_required_ = false;
    std::vector<ManagedAppStatus> apps_;
    std::vector<std::shared_ptr<const DecodedIcon>> icons_;
};

} // namespace kaiupdater
