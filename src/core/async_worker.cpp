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
    return "API " + std::to_string(rl.remaining) + "/" + std::to_string(rl.limit);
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
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
        cancel_requested_.store(true, std::memory_order_relaxed);
    }
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void AsyncWorker::start_load_inventory() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push({Task::Kind::LoadInventory, false, {}});
    }
    cv_.notify_one();
}

void AsyncWorker::start_check_all(bool force_refresh) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cancel_requested_.store(false, std::memory_order_relaxed);
        tasks_.push({Task::Kind::CheckAll, force_refresh, {}});
    }
    cv_.notify_one();
}

void AsyncWorker::start_install_indices(std::vector<std::size_t> indices) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        cancel_requested_.store(false, std::memory_order_relaxed);
        tasks_.push({Task::Kind::InstallIndices, false, std::move(indices)});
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
            if (stop_ && tasks_.empty()) {
                return;
            }
            task = std::move(tasks_.front());
            tasks_.pop();
        }
        if (stop_) {
            return;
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
        }
    }
}

void AsyncWorker::handle_load_inventory() {
    TransactionInstaller installer(sdmc_root_, self_nro_rel_path_);
    std::string rec_summary;
    std::string rec_err;
    (void)installer.recover_pending_transactions(rec_summary, rec_err);

    const std::filesystem::path cfg_path = resolve_sdmc_path("config/kaiupdater/config.json", sdmc_root_);
    const std::filesystem::path repos_path = resolve_sdmc_path("config/kaiupdater/repos.json", sdmc_root_);
    const std::filesystem::path state_path = resolve_sdmc_path("config/kaiupdater/state.json", sdmc_root_);
    const std::filesystem::path cache_path = resolve_sdmc_path("config/kaiupdater/cache.json", sdmc_root_);

    std::string err;
    (void)load_app_config_json(cfg_path, config_, err);
    (void)state_.load(state_path, err);
    (void)cache_.load(cache_path, err);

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
        ev.rate_limit_label = format_rate_limit(cache_.rate_limit());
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
        ev.rate_limit_label = format_rate_limit(cache_.rate_limit());
        push_event(std::move(ev));
        return;
    }

    const auto inv = inspect_local_inventory(entries, state_, sdmc_root_, true);
    (void)state_.save(state_path, err);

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
        if (item.entry.type != PackageType::Nro) {
            st.status = UpdateStatus::UnsupportedPackageType;
            st.status_detail = "ZIP package support scheduled for v0.2.0";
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

    std::string banner = rec_summary;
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
    push_event(std::move(ev));
}

void AsyncWorker::handle_check_all(bool force_refresh) {
    GitHubClient gh(http_);
    const std::filesystem::path cache_path = resolve_sdmc_path("config/kaiupdater/cache.json", sdmc_root_);
    std::string rl_label;
    std::size_t updates = 0;
    std::size_t errors = 0;

    for (std::size_t i = 0; i < apps_.size(); ++i) {
        if (cancel_requested_.load(std::memory_order_relaxed)) {
            break;
        }
        const auto& local = apps_[i].local;
        const ReleaseFetchResult fr = gh.fetch_release(
            local.entry, config_, cache_, now_epoch(), force_refresh, &cancel_requested_);
        apps_[i] = resolve_app_status(local, fr, self_nro_rel_path_);
        rl_label = format_rate_limit(fr.rate_limit);

        if (apps_[i].status == UpdateStatus::UpdateAvailable) {
            ++updates;
        } else if (apps_[i].status == UpdateStatus::CheckError ||
                   apps_[i].status == UpdateStatus::RateLimited ||
                   apps_[i].status == UpdateStatus::AmbiguousAsset) {
            ++errors;
        }

        WorkerEvent ev;
        ev.kind = WorkerEvent::Kind::CheckProgress;
        ev.index = i;
        ev.total_count = apps_.size();
        ev.single_app = apps_[i];
        ev.rate_limit_label = rl_label;
        push_event(std::move(ev));
    }

    std::string cache_err;
    (void)cache_.save(cache_path, cache_err);

    WorkerEvent done;
    done.kind = WorkerEvent::Kind::CheckFinished;
    done.cancelled = cancel_requested_.load(std::memory_order_relaxed);
    done.rate_limit_label = rl_label;
    if (done.cancelled) {
        done.text = "Update check cancelled";
    } else {
        done.text = "Checked " + std::to_string(apps_.size()) + " apps: " +
                    std::to_string(updates) + " update(s)" +
                    (errors > 0 ? (", " + std::to_string(errors) + " issue(s)") : "");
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

        if (res.ok) {
            ++succeeded;
            auto refreshed = inspect_local_inventory({app.local.entry}, state_, sdmc_root_, false);
            if (!refreshed.empty()) {
                ReleaseFetchResult fr;
                fr.status = ReleaseFetchStatus::Ok;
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
        push_event(std::move(item_ev));

        if (cancelled) {
            break;
        }
    }

    WorkerEvent done;
    done.kind = WorkerEvent::Kind::BatchFinished;
    done.succeeded = succeeded;
    done.failed = failed;
    done.cancelled = cancelled;
    if (cancelled) {
        done.text = "Update cancelled (installed " + std::to_string(succeeded) + ")";
    } else if (failed == 0) {
        done.text = "Successfully updated " + std::to_string(succeeded) + " app(s)";
    } else {
        done.text = "Updated " + std::to_string(succeeded) + ", failed " + std::to_string(failed);
    }
    push_event(std::move(done));
}

} // namespace kaiupdater
