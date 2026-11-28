#include "kaiupdater/async_worker.hpp"

#include <ctime>
#include <utility>

#include "kaiupdater/nro_parser.hpp"
#include "kaiupdater/repo_config.hpp"

namespace kaiupdater {

namespace {

std::string format_rate_limit(const RateLimitInfo& rl) {
    if (rl.limit <= 0 || rl.remaining < 0) {
        return {};
    }
    return std::to_string(rl.remaining) + " / " + std::to_string(rl.limit) + " left";
}

} // namespace

AsyncWorker::AsyncWorker(HttpClient& http,
                         std::filesystem::path sdmc_root,
                         IconDecoderFn icon_decoder,
                         std::string self_nro_rel_path,
                         std::function<std::uint64_t()> clock_fn)
    : http_(http),
      sdmc_root_(std::move(sdmc_root)),
      icon_decoder_(std::move(icon_decoder)),
      self_nro_rel_path_(std::move(self_nro_rel_path)),
      clock_fn_(std::move(clock_fn)),
      thread_(&AsyncWorker::thread_loop, this) {}

AsyncWorker::~AsyncWorker() {
    shutdown();
}

void AsyncWorker::shutdown() {
    std::thread to_join;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shutdown_called_) {
            return;
        }
        shutdown_called_ = true;
        stop_ = true;
        cancel_requested_.store(true, std::memory_order_relaxed);
        to_join = std::move(thread_);
    }
    cv_.notify_all();
    if (to_join.joinable()) {
        to_join.join();
    }
}

void AsyncWorker::start_load_inventory() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        tasks_.push({Task::Kind::LoadInventory, false, {}});
    }
    cv_.notify_one();
}

void AsyncWorker::start_check_all(bool force_refresh) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        cancel_requested_.store(false, std::memory_order_relaxed);
        tasks_.push({Task::Kind::CheckAll, force_refresh, {}});
    }
    cv_.notify_one();
}

void AsyncWorker::start_install_indices(std::vector<std::size_t> indices) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        cancel_requested_.store(false, std::memory_order_relaxed);
        tasks_.push({Task::Kind::InstallIndices, false, std::move(indices)});
    }
    cv_.notify_one();
}

void AsyncWorker::request_network_reset() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stop_) return;
        tasks_.push({Task::Kind::ResetNetwork, false, {}});
    }
    cv_.notify_one();
}

void AsyncWorker::request_cancel() {
    cancel_requested_.store(true, std::memory_order_relaxed);
}

void AsyncWorker::poll_events(std::vector<WorkerEvent>& out_events) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!events_.empty()) {
        out_events.insert(out_events.end(),
                          std::make_move_iterator(events_.begin()),
                          std::make_move_iterator(events_.end()));
        events_.clear();
    }
}

void AsyncWorker::push_event(WorkerEvent ev) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(std::move(ev));
}

std::uint64_t AsyncWorker::now_epoch() const {
    if (clock_fn_) {
        return clock_fn_();
    }
    const std::time_t t = std::time(nullptr);
    return t > 0 ? static_cast<std::uint64_t>(t) : 0;
}

void AsyncWorker::thread_loop() {
    for (;;) {
        Task task;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || !tasks_.empty(); });
            if (stop_) {
                return;
            }
            task = std::move(tasks_.front());
            tasks_.pop();
        }
        switch (task.kind) {
        case Task::Kind::LoadInventory:
            handle_load_inventory();
            break;
        case Task::Kind::CheckAll:
            handle_check_all(task.force_refresh);
            break;
        case Task::Kind::InstallIndices:
            handle_install_indices(task.indices);
            break;
        case Task::Kind::ResetNetwork:
            http_.reset_network_state();
            {
                WorkerEvent nev;
                nev.kind = WorkerEvent::Kind::NetworkResetDone;
                nev.ok = true;
                nev.recovery_required = recovery_required_;
                push_event(std::move(nev));
            }
            break;
        }
    }
}

void AsyncWorker::handle_load_inventory() {
    const std::filesystem::path cfg_path = resolve_sdmc_path("config/kaiupdater/config.json", sdmc_root_);
    const std::filesystem::path repos_path = resolve_sdmc_path("config/kaiupdater/repos.json", sdmc_root_);
    const std::filesystem::path state_path = resolve_sdmc_path("config/kaiupdater/state.json", sdmc_root_);
    const std::filesystem::path cache_path = resolve_sdmc_path("config/kaiupdater/cache.json", sdmc_root_);

    std::string err;
    (void)load_app_config_json(cfg_path, config_, err);
    std::string state_err;
    const bool state_loaded = state_.load(state_path, state_err);
    (void)cache_.load(cache_path, err);
    if (!state_loaded) {
        recovery_required_ = true;
    }

    TransactionInstaller installer(sdmc_root_, self_nro_rel_path_);
    const RecoveryOutcome rec = installer.recover_pending_transactions(&state_, &state_path);
    recovery_required_ = recovery_required_ || rec.recovery_required || installer.has_unresolved_journal();

    std::vector<RepositoryEntry> entries;
    std::string repos_err;
    std::error_code ec;
    if (!std::filesystem::exists(repos_path, ec)) {
        apps_.clear();
        icons_.clear();
        WorkerEvent ev;
        ev.kind = WorkerEvent::Kind::InventoryLoaded;
        ev.ok = false;
        ev.text = "No config found at sdmc:/config/kaiupdater/repos.json";
        if (!state_loaded) {
            ev.text += " | " + state_err;
        }
        ev.rate_limit_label = format_rate_limit(cache_.rate_limit());
        ev.recovery_required = recovery_required_;
        push_event(std::move(ev));
        return;
    }

    if (!load_repos_json(repos_path, entries, repos_err)) {
        apps_.clear();
        icons_.clear();
        WorkerEvent ev;
        ev.kind = WorkerEvent::Kind::InventoryLoaded;
        ev.ok = false;
        ev.text = repos_err;
        if (!state_loaded) {
            ev.text += " | " + state_err;
        }
        ev.rate_limit_label = format_rate_limit(cache_.rate_limit());
        ev.recovery_required = recovery_required_;
        push_event(std::move(ev));
        return;
    }

    // Recovery-required mode must not drop installation records or rewrite state.json.
    const bool persist_inventory = state_loaded && !recovery_required_;
    const auto inv = inspect_local_inventory(entries, state_, sdmc_root_, persist_inventory);
    std::string save_err;
    if (persist_inventory && !state_.save(state_path, save_err)) {
        recovery_required_ = true;
    }

    apps_.clear();
    icons_.clear();
    apps_.reserve(inv.size());
    icons_.reserve(inv.size());

    std::size_t invalidated_count = 0;
    for (const auto& item : inv) {
        if (item.state_invalidated_externally) {
            ++invalidated_count;
        }
        ManagedAppStatus st;
        st.local = item;
        st.protected_target = is_protected_path(item.entry.canonical_target_rel, self_nro_rel_path_);
        st.unauthorized_target = !is_authorized_v1_nro_target(item.entry.canonical_target_rel, self_nro_rel_path_);
        if (item.entry.type != PackageType::Nro) {
            st.status = UpdateStatus::UnsupportedPackageType;
            st.status_detail = "ZIP package support scheduled for v0.2.0";
        } else if (st.protected_target || st.unauthorized_target) {
            st.status = UpdateStatus::UnauthorizedTarget;
            st.status_detail = st.protected_target
                ? ("Protected destination blocked: " + item.entry.canonical_target_rel)
                : ("Destination must be under sdmc:/switch/*.nro: " + item.entry.canonical_target_rel);
        } else if (!item.installed) {
            st.status = UpdateStatus::NotInstalled;
            st.status_detail = "Not installed locally; press X to check releases";
        } else {
            st.status = UpdateStatus::NotChecked;
            st.status_detail = item.effective_local_version.empty()
                ? "Installed (no NACP version); press X to check"
                : ("Installed " + item.effective_local_version + "; press X to check");
        }

        // Hydrate cached release metadata if present
        const auto cached = cache_.find(GitHubClient::make_cache_key(item.entry));
        if (cached.has_value()) {
            ReleaseFetchResult fr;
            fr.status = ReleaseFetchStatus::NotModifiedFromCache;
            fr.freshness = ReleaseFreshness::StaleCache;
            fr.from_cache = true;
            fr.release = cached->release;
            st = resolve_app_status(item, fr, self_nro_rel_path_);
        }

        std::shared_ptr<const DecodedIcon> decoded;
        if (icon_decoder_ && item.installed && item.nro.valid_aset && item.nro.icon_size > 0) {
            std::vector<std::uint8_t> jpeg;
            const std::filesystem::path nro_abs =
                resolve_sdmc_path(item.entry.canonical_target_rel, sdmc_root_);
            if (read_nro_icon_bytes(nro_abs, item.nro, jpeg)) {
                decoded = icon_decoder_(jpeg);
            }
        }

        apps_.push_back(std::move(st));
        icons_.push_back(std::move(decoded));
    }

    std::string banner;
    if (!state_loaded) {
        banner = "RECOVERY REQUIRED: " + state_err;
    } else if (recovery_required_) {
        banner = "RECOVERY REQUIRED: " + (rec.error.empty() ? state_err : rec.error);
    } else {
        banner = rec.summary;
    }
    if (!save_err.empty()) {
        if (!banner.empty()) banner += " | ";
        banner += "state save failed: " + save_err;
    }
    if (invalidated_count > 0) {
        if (!banner.empty()) banner += " | ";
        banner += std::to_string(invalidated_count) + " modified externally (re-read NACP)";
    }

    WorkerEvent ev;
    ev.kind = WorkerEvent::Kind::InventoryLoaded;
    ev.ok = true;
    ev.text = banner;
    ev.rate_limit_label = format_rate_limit(cache_.rate_limit());
    ev.apps = apps_;
    ev.icons = icons_;
    ev.recovery_required = recovery_required_;
    push_event(std::move(ev));
}

void AsyncWorker::handle_check_all(bool force_refresh) {
    GitHubClient gh(http_);
    const std::filesystem::path state_path = resolve_sdmc_path("config/kaiupdater/state.json", sdmc_root_);
    const std::filesystem::path cache_path = resolve_sdmc_path("config/kaiupdater/cache.json", sdmc_root_);
    std::string rl_label = format_rate_limit(cache_.rate_limit());
    std::string state_save_err;
    std::size_t updates = 0;
    std::size_t errors = 0;

    // Refresh on-disk NRO metadata & SHA-256 inventory before checking updates
    if (!apps_.empty()) {
        std::vector<RepositoryEntry> entries;
        entries.reserve(apps_.size());
        for (const auto& a : apps_) {
            entries.push_back(a.local.entry);
        }
        const bool persist_inventory = !recovery_required_;
        const auto refreshed = inspect_local_inventory(entries, state_, sdmc_root_, persist_inventory);
        if (persist_inventory && !state_.save(state_path, state_save_err)) {
            recovery_required_ = true;
        }
        for (std::size_t i = 0; i < apps_.size() && i < refreshed.size(); ++i) {
            apps_[i].local = refreshed[i];
        }
    }

    std::unordered_map<std::string, ReleaseFetchResult> dedup_fetches;

    for (std::size_t i = 0; i < apps_.size(); ++i) {
        if (cancel_requested_.load(std::memory_order_relaxed)) {
            break;
        }
        const auto& local = apps_[i].local;
        const std::string key = GitHubClient::make_cache_key(local.entry);
        ReleaseFetchResult fr;
        const auto found = dedup_fetches.find(key);
        if (found != dedup_fetches.end()) {
            fr = found->second;
        } else {
            fr = gh.fetch_release(
                local.entry, config_, cache_, now_epoch(), force_refresh, &cancel_requested_);
            dedup_fetches.emplace(key, fr);
        }

        apps_[i] = resolve_app_status(local, fr, self_nro_rel_path_);
        if (fr.rate_limit.limit > 0 || fr.rate_limit.remaining >= 0) {
            rl_label = format_rate_limit(fr.rate_limit);
        }

        if (apps_[i].status == UpdateStatus::UpdateAvailable) {
            ++updates;
        } else if (apps_[i].status == UpdateStatus::CheckError ||
                   apps_[i].status == UpdateStatus::RateLimited ||
                   apps_[i].status == UpdateStatus::AmbiguousAsset ||
                   apps_[i].status == UpdateStatus::MissingChecksumManifest ||
                   apps_[i].status == UpdateStatus::UnauthorizedTarget) {
            ++errors;
        }

        WorkerEvent ev;
        ev.kind = WorkerEvent::Kind::CheckProgress;
        ev.index = i;
        ev.total_count = apps_.size();
        ev.single_app = apps_[i];
        ev.rate_limit_label = rl_label;
        ev.recovery_required = recovery_required_;
        push_event(std::move(ev));
    }

    std::string cache_err;
    const bool cache_saved = cache_.save(cache_path, cache_err);

    WorkerEvent done;
    done.kind = WorkerEvent::Kind::CheckFinished;
    done.cancelled = cancel_requested_.load(std::memory_order_relaxed);
    done.rate_limit_label = rl_label;
    done.recovery_required = recovery_required_;
    if (done.cancelled) {
        done.text = "Update check cancelled";
    } else {
        done.text = "Checked " + std::to_string(apps_.size()) + " apps: " +
                    std::to_string(updates) + " update(s)" +
                    (errors > 0 ? (", " + std::to_string(errors) + " issue(s)") : "");
    }
    if (!state_save_err.empty()) {
        done.text += " | state save failed: " + state_save_err;
    }
    if (!cache_saved) {
        done.text += " | cache save failed: " + cache_err;
    }
    push_event(std::move(done));
}

void AsyncWorker::handle_install_indices(const std::vector<std::size_t>& indices) {
    GitHubClient gh(http_);
    TransactionInstaller installer(sdmc_root_, self_nro_rel_path_);
    const std::filesystem::path state_path = resolve_sdmc_path("config/kaiupdater/state.json", sdmc_root_);

    std::size_t succeeded = 0;
    std::size_t failed = 0;
    bool cancelled = false;

    for (std::size_t step = 0; step < indices.size(); ++step) {
        if (cancel_requested_.load(std::memory_order_relaxed)) {
            cancelled = true;
            break;
        }
        const std::size_t app_idx = indices[step];
        if (app_idx >= apps_.size()) {
            continue;
        }

        const auto& app = apps_[app_idx];
        auto prog_cb = [this, step, &indices, &app](std::uint64_t dl, std::uint64_t total) -> bool {
            WorkerEvent pev;
            pev.kind = WorkerEvent::Kind::InstallProgress;
            pev.index = step;
            pev.total_count = indices.size();
            pev.bytes = dl;
            pev.total_bytes = total;
            pev.text = app.local.entry.name;
            push_event(std::move(pev));
            return !cancel_requested_.load(std::memory_order_relaxed);
        };

        const InstallResult res = installer.install_nro(
            app, gh, config_, state_, state_path, prog_cb, &cancel_requested_, now_epoch());

        if (res.recovery_required) {
            recovery_required_ = true;
        }

        if (res.ok) {
            ++succeeded;
            auto refreshed = inspect_local_inventory({app.local.entry}, state_, sdmc_root_, false);
            if (!refreshed.empty()) {
                ReleaseFetchResult fr;
                fr.status = ReleaseFetchStatus::Ok;
                fr.freshness = ReleaseFreshness::Fresh;
                fr.release = app.release;
                apps_[app_idx] = resolve_app_status(refreshed[0], fr, self_nro_rel_path_);
            }
        } else if (res.cancelled) {
            cancelled = true;
        } else {
            ++failed;
        }

        WorkerEvent item_ev;
        item_ev.kind = WorkerEvent::Kind::InstallItemDone;
        item_ev.index = app_idx;
        item_ev.ok = res.ok;
        item_ev.cancelled = res.cancelled;
        item_ev.text = res.error;
        item_ev.single_app = apps_[app_idx];
        item_ev.recovery_required = recovery_required_;
        push_event(std::move(item_ev));

        if (cancelled || res.recovery_required) {
            break;
        }
    }

    WorkerEvent done;
    done.kind = WorkerEvent::Kind::BatchFinished;
    done.succeeded = succeeded;
    done.failed = failed;
    done.cancelled = cancelled;
    done.recovery_required = recovery_required_;
    if (done.recovery_required) {
        done.text = "Recovery required before further installs";
    } else if (cancelled) {
        done.text = "Update cancelled (installed " + std::to_string(succeeded) + ")";
    } else if (failed == 0) {
        done.text = "Successfully updated " + std::to_string(succeeded) + " app(s)";
    } else {
        done.text = "Updated " + std::to_string(succeeded) + ", failed " + std::to_string(failed);
    }
    push_event(std::move(done));
}

} // namespace kaiupdater
