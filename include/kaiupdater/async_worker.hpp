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
    void start_batch_install(std::vector<std::size_t> indices) override;
    void start_confirm_source(std::size_t index, std::string package_id) override;
    void start_bind_source(std::size_t index, std::string input) override;
    void start_restore_upstream(std::size_t index) override;
    void start_add_app(std::string input) override;
    void start_toggle_custom_channel(std::size_t index) override;
    void start_unbind_source(std::size_t index) override;
    void start_toggle_manual_update(std::size_t index) override;
    void start_select_asset(std::size_t index, std::string name) override;
    void start_release_notes(std::size_t index) override;
    void start_kaihen_diagnostics() override;
    void request_network_reset() override;
    void request_cancel() override;
    void shutdown() override;
    void poll_events(std::vector<WorkerEvent>& out_events) override;

private:
    struct Task {
        enum class Kind { LoadInventory, CheckAll, InstallIndices, BatchInstall, ResetNetwork,
                          ConfirmSource, BindSource, RestoreUpstream, ToggleChannel, UnbindSource, ToggleManualUpdate, SelectAsset, AddApp, ReleaseNotes, InspectKaihen };
        Kind kind = Kind::LoadInventory;
        bool force_refresh = false;
        std::vector<std::size_t> indices{};
        std::size_t index = 0;
        std::string text{};
    };

    void enqueue(Task task);
    void thread_loop();
    void push_event(WorkerEvent ev);
    std::uint64_t now_epoch() const;
    void handle_load_inventory();
    void handle_check_all(bool force_refresh);
    void handle_install_indices(const std::vector<std::size_t>& indices, bool batch);
    void handle_source_change(const Task& task);
    void handle_edit_source(const Task& task);
    void handle_add_app(std::string_view input);
    void handle_release_notes(std::size_t index);
    void handle_kaihen_diagnostics();
    void rebuild_inventory(bool check_custom, bool force_refresh = false,
                           std::string_view custom_target = {}, bool force_rehash = false,
                           bool report_loading = false);
    void publish_inventory(WorkerEvent::Kind kind, bool ok, std::string text,
                           std::optional<std::size_t> focus_index = std::nullopt);
    ManagedAppStatus plan_app(const LocalInventoryItem& local, bool check_custom, bool force_refresh,
                              std::unordered_map<std::string, ReleaseFetchResult>& fetches);
    bool load_sources(std::string& error);
    bool set_binding(const SourceBinding& binding, const CustomRepoEntry* custom, std::string& error);
    InstallResult install_app(const ManagedAppStatus& app, DownloadProgressFn progress);
    const CatalogSnapshot* snapshot() const;

    std::filesystem::path config_path(std::string_view filename) const;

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


    // Worker-owned state (accessed strictly by worker thread)
    CatalogClient catalog_;
    SourceBindingStore bindings_;
    CustomRepoStore custom_repos_;
    bool sources_loaded_ = false;
    AppConfig config_;
    InstallStateStore state_;
    ReleaseCacheStore cache_;
    bool recovery_required_ = false;
    std::vector<ManagedAppStatus> apps_;
    std::vector<std::shared_ptr<const DecodedIcon>> icons_;
    std::thread thread_;
};

} // namespace kaiupdater
