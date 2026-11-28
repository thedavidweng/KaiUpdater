#include "kaiupdater/updater_shell.hpp"

#include <algorithm>
#include <cstdlib>

#include "kaiupdater/ui_layout.hpp"

namespace kaiupdater {

namespace {

struct ScopedTeardowns {
    PlatformServices& platform;
    std::vector<void (PlatformServices::*)()> steps;

    ~ScopedTeardowns() {
        for (auto it = steps.rbegin(); it != steps.rend(); ++it) {
            (platform.*(*it))();
        }
    }
};

UiAppRow to_ui_row(const ManagedAppStatus& st, std::shared_ptr<const DecodedIcon> icon) {
    UiAppRow r;
    r.id = st.local.entry.id;
    r.name = st.local.entry.name;
    r.repo = st.local.entry.repo;
    r.target_rel = st.local.entry.canonical_target_rel;
    r.local_version = st.local.effective_local_version;
    if (st.release.has_value()) {
        r.remote_version = st.release->tag_name;
        r.release_notes = st.release->body;
    }
    r.status = st.status;
    r.status_detail = st.status_detail;
    r.freshness = st.freshness;
    r.protected_target = st.protected_target;
    r.unauthorized_target = st.unauthorized_target;
    r.has_cryptographic_verification = st.has_cryptographic_verification;
    r.from_cache = st.from_cache;
    r.icon = std::move(icon);
    return r;
}

} // namespace

UpdaterController::UpdaterController(WorkerBackend& worker,
                                     std::uint32_t viewport_w,
                                     std::uint32_t viewport_h,
                                     bool dark_theme,
                                     bool network_connected)
    : worker_(worker) {
    view_.viewport_w = viewport_w;
    view_.viewport_h = viewport_h;
    view_.dark_theme = dark_theme;
    view_.network_connected = network_connected;
    view_.banner = "Loading local inventory...";
    view_.busy = true;
    const UiLayout layout = compute_ui_layout(viewport_w, viewport_h, true);
    view_.visible_rows = layout.visible_rows;
    worker_.start_load_inventory();
}

void UpdaterController::set_viewport(std::uint32_t w, std::uint32_t h) {
    view_.viewport_w = w;
    view_.viewport_h = h;
    const UiLayout layout = compute_ui_layout(w, h, !view_.banner.empty());
    view_.visible_rows = layout.visible_rows;
    ensure_selection_visible();
}

void UpdaterController::set_network_connected(bool connected) {
    view_.network_connected = connected;
}

void UpdaterController::set_theme(bool dark) {
    view_.dark_theme = dark;
}

void UpdaterController::apply_app_update(std::size_t idx, const ManagedAppStatus& st) {
    if (idx >= raw_apps_.size() || idx >= view_.rows.size()) {
        return;
    }
    raw_apps_[idx] = st;
    auto old_icon = view_.rows[idx].icon;
    view_.rows[idx] = to_ui_row(st, std::move(old_icon));
}

bool UpdaterController::handle_worker_events() {
    std::vector<WorkerEvent> events;
    worker_.poll_events(events);
    if (events.empty()) {
        return false;
    }

    for (const auto& ev : events) {
        switch (ev.kind) {
        case WorkerEvent::Kind::InventoryLoaded:
            view_.busy = false;
            view_.recovery_required = ev.recovery_required;
            if (!ev.rate_limit_label.empty()) {
                view_.rate_limit_label = ev.rate_limit_label;
            }
            if (!ev.ok) {
                raw_apps_.clear();
                view_.rows.clear();
                view_.banner = ev.text;
                view_.selected = 0;
                view_.scroll_offset = 0;
            } else {
                raw_apps_ = ev.apps;
                view_.rows.clear();
                view_.rows.reserve(ev.apps.size());
                for (std::size_t i = 0; i < ev.apps.size(); ++i) {
                    const auto icon = (i < ev.icons.size()) ? ev.icons[i] : nullptr;
                    view_.rows.push_back(to_ui_row(ev.apps[i], icon));
                }
                view_.selected = 0;
                view_.scroll_offset = 0;
                view_.banner = ev.text.empty() ? "Press X to check GitHub releases" : ev.text;
            }
            if (view_.recovery_required) {
                view_.modal = ModalKind::Error;
                view_.modal_title = "Recovery Required";
                view_.modal_body = ev.text +
                    "\nNew installations are blocked until unresolved recovery artifacts under "
                    "sdmc:/config/kaiupdater/tmp/ are inspected or cleared.";
            }
            set_viewport(view_.viewport_w, view_.viewport_h);
            break;

        case WorkerEvent::Kind::CheckProgress:
            apply_app_update(ev.index, ev.single_app);
            if (!ev.rate_limit_label.empty()) {
                view_.rate_limit_label = ev.rate_limit_label;
            }
            view_.banner = "Checking releases (" + std::to_string(ev.index + 1) + "/" +
                           std::to_string(ev.total_count) + ")...";
            break;

        case WorkerEvent::Kind::CheckFinished:
            view_.busy = false;
            if (!ev.rate_limit_label.empty()) {
                view_.rate_limit_label = ev.rate_limit_label;
            }
            view_.banner = ev.text;
            set_viewport(view_.viewport_w, view_.viewport_h);
            break;

        case WorkerEvent::Kind::InstallProgress:
            view_.modal = ModalKind::Progress;
            view_.modal_title = "Installing " + ev.text;
            view_.progress_step = ev.index + 1;
            view_.progress_steps = ev.total_count;
            view_.progress_bytes = ev.bytes;
            view_.progress_total = ev.total_bytes;
            view_.modal_body = "Step " + std::to_string(view_.progress_step) + "/" +
                               std::to_string(view_.progress_steps);
            break;

        case WorkerEvent::Kind::InstallItemDone:
            apply_app_update(ev.index, ev.single_app);
            if (ev.recovery_required) {
                view_.recovery_required = true;
            }
            if (!ev.ok && !ev.cancelled && !ev.text.empty()) {
                view_.modal = ModalKind::Error;
                view_.modal_title = ev.recovery_required ? "Recovery Required" : "Install Failed";
                view_.modal_body = ev.text;
            }
            break;

        case WorkerEvent::Kind::BatchFinished:
            view_.busy = false;
            if (ev.recovery_required) {
                view_.recovery_required = true;
            }
            if (view_.modal == ModalKind::Progress) {
                view_.modal = ModalKind::None;
            }
            view_.banner = ev.text;
            set_viewport(view_.viewport_w, view_.viewport_h);
            break;

        case WorkerEvent::Kind::NetworkResetDone:
            if (ev.recovery_required) {
                view_.recovery_required = true;
            }
            break;
        }
    }
    return true;
}

void UpdaterController::ensure_selection_visible() {
    if (view_.rows.empty()) {
        view_.selected = 0;
        view_.scroll_offset = 0;
        return;
    }
    if (view_.selected >= view_.rows.size()) {
        view_.selected = view_.rows.size() - 1;
    }
    if (view_.selected < view_.scroll_offset) {
        view_.scroll_offset = view_.selected;
    } else if (view_.selected >= view_.scroll_offset + view_.visible_rows) {
        view_.scroll_offset = view_.selected - view_.visible_rows + 1;
    }
}

void UpdaterController::open_primary_action() {
    if (view_.rows.empty() || view_.selected >= raw_apps_.size()) {
        return;
    }
    if (view_.recovery_required) {
        view_.modal = ModalKind::Error;
        view_.modal_title = "Recovery Required";
        view_.modal_body = "Installations are blocked while an unresolved or corrupt transaction "
                           "journal exists in sdmc:/config/kaiupdater/tmp/.";
        return;
    }

    const auto& st = raw_apps_[view_.selected];
    const auto& row = view_.rows[view_.selected];

    if (st.protected_target || st.unauthorized_target ||
        st.status == UpdateStatus::UnauthorizedTarget) {
        view_.modal = ModalKind::Error;
        view_.modal_title = "Blocked Target";
        view_.modal_body = "Writes to " + row.target_rel + " are blocked in v0.1.0.";
        return;
    }

    if (st.configured_checksum_missing || st.status == UpdateStatus::MissingChecksumManifest) {
        view_.modal = ModalKind::Error;
        view_.modal_title = row.name + " — Missing Checksum";
        view_.modal_body = st.status_detail;
        return;
    }

    auto verification_note = [&]() -> std::string {
        if (!st.has_cryptographic_verification) {
            return "\nWARNING: No cryptographic digest or checksum manifest available for this asset.";
        }
        return "\nVerification: SHA-256 digest / checksum manifest";
    };

    if (st.status == UpdateStatus::UpdateAvailable ||
        st.status == UpdateStatus::NotInstalled ||
        st.status == UpdateStatus::AssetChanged) {
        pending_action_ = PendingAction::SingleInstall;
        pending_indices_ = {view_.selected};
        view_.modal = ModalKind::ConfirmAction;
        view_.modal_focus_confirm =
            (st.status != UpdateStatus::AssetChanged) && st.has_cryptographic_verification;
        if (st.status == UpdateStatus::NotInstalled) {
            view_.modal_title = "Install " + row.name;
            view_.modal_confirm_label = "Install";
        } else if (st.status == UpdateStatus::AssetChanged) {
            view_.modal_title = "Asset Changed: " + row.name;
            view_.modal_confirm_label = "Reinstall";
        } else {
            view_.modal_title = "Update " + row.name;
            view_.modal_confirm_label = "Update";
        }
        view_.modal_body = "Target: sdmc:/" + row.target_rel + "\nRelease: " + row.remote_version +
                           "\nAsset: " + (st.selected_asset.has_value() ? st.selected_asset->name : "") +
                           verification_note();
        return;
    }

    if (st.status == UpdateStatus::LocalNewer || st.status == UpdateStatus::UnknownVersion) {
        pending_action_ = PendingAction::SingleInstall;
        pending_indices_ = {view_.selected};
        view_.modal = ModalKind::ConfirmAction;
        view_.modal_focus_confirm = false; // Default focus on Cancel for downgrade/unknown override
        view_.modal_title = "Confirm Overwrite: " + row.name;
        view_.modal_confirm_label = "Overwrite";
        view_.modal_body = st.status_detail + "\nTarget: sdmc:/" + row.target_rel +
                           "\nRemote: " + row.remote_version + verification_note();
        return;
    }

    if (st.status == UpdateStatus::UpToDate) {
        open_notes_modal();
        return;
    }

    view_.modal = ModalKind::Error;
    view_.modal_title = row.name + " — " + update_status_label(st.status);
    view_.modal_body = st.status_detail;
    if (!st.ambiguous_candidates.empty()) {
        view_.modal_body += "\nMatched assets:";
        for (const auto& name : st.ambiguous_candidates) {
            view_.modal_body += "\n - " + name;
        }
    }
}

void UpdaterController::open_batch_confirm() {
    if (view_.recovery_required) {
        view_.modal = ModalKind::Error;
        view_.modal_title = "Recovery Required";
        view_.modal_body = "Batch updates are blocked while an unresolved or corrupt transaction "
                           "journal exists in sdmc:/config/kaiupdater/tmp/.";
        return;
    }
    const auto indices = select_batch_update_indices(raw_apps_);
    std::size_t unverified_updates = 0;
    for (const auto& st : raw_apps_) {
        if (st.status == UpdateStatus::UpdateAvailable && !st.has_cryptographic_verification) {
            ++unverified_updates;
        }
    }
    if (indices.empty()) {
        view_.banner = unverified_updates > 0
            ? ("Skipped " + std::to_string(unverified_updates) + " unverified update(s); confirm individually with A")
            : "No verified updates eligible for batch update";
        return;
    }
    pending_action_ = PendingAction::BatchInstall;
    pending_indices_ = indices;
    view_.modal = ModalKind::ConfirmAction;
    view_.modal_focus_confirm = true;
    view_.modal_title = "Batch Update (" + std::to_string(indices.size()) + " apps)";
    view_.modal_confirm_label = "Update All";
    view_.modal_body = "Updates " + std::to_string(indices.size()) +
                       " verified app(s). LocalNewer, UnknownVersion, AssetChanged, Ambiguous, and "
                       "unverified entries are skipped.";
    if (unverified_updates > 0) {
        view_.modal_body += "\n(" + std::to_string(unverified_updates) +
                            " unverified update(s) require manual confirmation via A)";
    }
}

void UpdaterController::open_notes_modal() {
    if (view_.rows.empty() || view_.selected >= view_.rows.size()) {
        return;
    }
    const auto& row = view_.rows[view_.selected];
    view_.modal = ModalKind::ReleaseNotes;
    view_.notes_scroll = 0;
    view_.modal_title = row.name + (row.remote_version.empty() ? "" : (" " + row.remote_version));
    view_.modal_body = row.release_notes.empty()
        ? "No release notes loaded yet. Press X to check GitHub releases."
        : row.release_notes;
}

void UpdaterController::confirm_pending_action() {
    if (pending_indices_.empty()) {
        view_.modal = ModalKind::None;
        return;
    }
    view_.busy = true;
    view_.modal = ModalKind::Progress;
    view_.progress_bytes = 0;
    view_.progress_total = 0;
    view_.progress_step = 1;
    view_.progress_steps = pending_indices_.size();
    view_.modal_title = "Preparing download...";
    view_.modal_body = "Starting staged transfer";
    worker_.start_install_indices(pending_indices_);
    pending_action_ = PendingAction::None;
    pending_indices_.clear();
}

bool UpdaterController::step(const InputSnapshot& input, bool& out_exit_requested) {
    out_exit_requested = false;
    bool dirty = handle_worker_events();

    const bool any_held = input.up_held || input.down_held || input.left_held || input.right_held ||
                          input.a_held || input.b_held || input.x_held || input.y_held ||
                          input.l_held || input.r_held || input.plus_held || input.touch.active;
    if (input.boundary_reset) {
        suppress_until_release_ = true;
    } else if (suppress_until_release_ && !any_held) {
        suppress_until_release_ = false;
    }

    auto edge = [&](bool now, bool& prev) -> bool {
        const bool fire = !suppress_until_release_ && now && !prev;
        prev = now;
        return fire;
    };

    const bool plus_down = edge(input.plus_held, prev_plus_);
    const bool a_down = edge(input.a_held, prev_a_);
    const bool b_down = edge(input.b_held, prev_b_);
    const bool x_down = edge(input.x_held, prev_x_);
    const bool y_down = edge(input.y_held, prev_y_);
    const bool l_down = edge(input.l_held, prev_l_);
    const bool r_down = edge(input.r_held, prev_r_);
    const bool left_down = edge(input.left_held, prev_left_);
    const bool right_down = edge(input.right_held, prev_right_);
    const bool up_step = up_rep_.step(input.up_held, suppress_until_release_);
    const bool down_step = down_rep_.step(input.down_held, suppress_until_release_);

    if (plus_down) {
        worker_.request_cancel();
        out_exit_requested = true;
        return dirty;
    }

    // Touch handling
    bool touch_tap = false;
    std::int32_t tap_x = 0;
    std::int32_t tap_y = 0;
    if (!suppress_until_release_) {
        if (input.touch.active && !prev_touch_) {
            touch_start_x_ = input.touch.x;
            touch_start_y_ = input.touch.y;
            touch_dragged_ = false;
        } else if (input.touch.active && prev_touch_) {
            if (std::abs(input.touch.y - touch_start_y_) > 18) {
                touch_dragged_ = true;
            }
        } else if (!input.touch.active && prev_touch_ && !touch_dragged_) {
            touch_tap = true;
            tap_x = touch_start_x_;
            tap_y = touch_start_y_;
        }
    }
    prev_touch_ = input.touch.active;

    if (view_.modal != ModalKind::None) {
        if (view_.modal == ModalKind::Progress) {
            if (b_down) {
                worker_.request_cancel();
                view_.modal_body = "Cancelling...";
                dirty = true;
            }
            return dirty;
        }
        if (view_.modal == ModalKind::ConfirmAction) {
            if (left_down || right_down) {
                view_.modal_focus_confirm = !view_.modal_focus_confirm;
                dirty = true;
            }
            if (b_down) {
                view_.modal = ModalKind::None;
                pending_action_ = PendingAction::None;
                pending_indices_.clear();
                dirty = true;
            } else if (a_down) {
                if (view_.modal_focus_confirm) {
                    confirm_pending_action();
                } else {
                    view_.modal = ModalKind::None;
                    pending_action_ = PendingAction::None;
                    pending_indices_.clear();
                }
                dirty = true;
            } else if (touch_tap) {
                const UiLayout layout = compute_ui_layout(view_.viewport_w, view_.viewport_h, !view_.banner.empty());
                if (layout.modal_confirm_btn.contains(tap_x, tap_y)) {
                    confirm_pending_action();
                    dirty = true;
                } else if (layout.modal_cancel_btn.contains(tap_x, tap_y)) {
                    view_.modal = ModalKind::None;
                    pending_action_ = PendingAction::None;
                    pending_indices_.clear();
                    dirty = true;
                }
            }
            return dirty;
        }
        if (view_.modal == ModalKind::ReleaseNotes) {
            if (up_step && view_.notes_scroll > 0) {
                --view_.notes_scroll;
                dirty = true;
            } else if (down_step) {
                ++view_.notes_scroll;
                dirty = true;
            }
            if (b_down || l_down || r_down ||
                (touch_tap && compute_ui_layout(view_.viewport_w, view_.viewport_h, !view_.banner.empty())
                                  .modal_close_btn.contains(tap_x, tap_y))) {
                view_.modal = ModalKind::None;
                dirty = true;
            }
            return dirty;
        }
        // ModalKind::Error
        if (b_down || a_down ||
            (touch_tap && compute_ui_layout(view_.viewport_w, view_.viewport_h, !view_.banner.empty())
                              .modal_close_btn.contains(tap_x, tap_y))) {
            view_.modal = ModalKind::None;
            dirty = true;
        }
        return dirty;
    }

    // Main list interactions
    if (!view_.rows.empty()) {
        if (up_step) {
            if (view_.selected > 0) {
                --view_.selected;
            } else {
                view_.selected = view_.rows.size() - 1;
            }
            ensure_selection_visible();
            dirty = true;
        } else if (down_step) {
            view_.selected = (view_.selected + 1) % view_.rows.size();
            ensure_selection_visible();
            dirty = true;
        }
    }

    if (!view_.busy) {
        if (x_down) {
            view_.busy = true;
            view_.banner = "Checking GitHub releases...";
            worker_.start_check_all(false);
            dirty = true;
        } else if (y_down) {
            open_batch_confirm();
            dirty = true;
        } else if (a_down) {
            open_primary_action();
            dirty = true;
        } else if (l_down || r_down) {
            open_notes_modal();
            dirty = true;
        }
    } else if (b_down) {
        worker_.request_cancel();
        view_.banner = "Cancelling...";
        dirty = true;
    }

    if (touch_tap && !view_.rows.empty()) {
        const UiLayout layout = compute_ui_layout(view_.viewport_w, view_.viewport_h, !view_.banner.empty());
        for (std::size_t vi = 0; vi < layout.visible_rows; ++vi) {
            const std::size_t idx = view_.scroll_offset + vi;
            if (idx >= view_.rows.size()) break;
            if (layout.row_rect(vi).contains(tap_x, tap_y)) {
                if (view_.selected == idx && !view_.busy) {
                    open_primary_action();
                } else {
                    view_.selected = idx;
                }
                dirty = true;
                break;
            }
        }
    }

    return dirty;
}

AppShell::AppShell(PlatformServices& platform, WorkerBackend& worker)
    : platform_(platform), worker_(worker) {}

ShellOutcome AppShell::run() {
    ScopedTeardowns teardowns{platform_, {}};
    struct WorkerShutdownGuard {
        WorkerBackend& worker;
        ~WorkerShutdownGuard() {
            worker.request_cancel();
            worker.shutdown();
        }
    } worker_guard{worker_};

    struct InitStep {
        const char* name;
        ServiceResult (PlatformServices::*init)();
        void (PlatformServices::*exit)();
        bool fatal_if_failed;
    };

    const InitStep steps[] = {
        {"exit_lock", &PlatformServices::init_exit_lock, &PlatformServices::exit_exit_lock, true},
        {"display", &PlatformServices::init_display, &PlatformServices::exit_display, true},
        {"input", &PlatformServices::init_input, &PlatformServices::exit_input, true},
        {"shared_font", &PlatformServices::init_shared_font, &PlatformServices::exit_shared_font, false},
        {"network", &PlatformServices::init_network, &PlatformServices::exit_network, false},
    };

    bool display_ready = false;
    bool network_ok = false;
    for (const auto& step : steps) {
        const ServiceResult res = (platform_.*step.init)();
        if (!res.ok) {
            if (step.fatal_if_failed) {
                if (display_ready) {
                    UpdaterView err_view;
                    err_view.viewport_w = platform_.viewport_width();
                    err_view.viewport_h = platform_.viewport_height();
                    err_view.init_error = true;
                    err_view.init_error_stage = step.name;
                    err_view.init_error_code = res.code;
                    platform_.render(err_view);
                    bool prev_plus = false;
                    for (;;) {
                        const InputSnapshot s = platform_.poll_frame();
                        if (!s.applet_running) break;
                        const bool p_down = s.plus_held && !prev_plus && !s.boundary_reset;
                        prev_plus = s.plus_held;
                        if (p_down) break;
                    }
                }
                return ShellOutcome{ShellExitReason::InitFailed, step.name, res.code};
            }
            continue;
        }
        teardowns.steps.push_back(step.exit);
        if (std::string(step.name) == "display") {
            display_ready = true;
        }
        if (std::string(step.name) == "network") {
            network_ok = true;
        }
    }

    UpdaterController controller(worker_,
                                 platform_.viewport_width(),
                                 platform_.viewport_height(),
                                 platform_.read_dark_theme(),
                                 network_ok && platform_.is_network_connected());
    platform_.render(controller.view());

    for (;;) {
        const InputSnapshot snap = platform_.poll_frame();
        if (!snap.applet_running) {
            worker_.request_cancel();
            return ShellOutcome{ShellExitReason::AppletExit, {}, 0};
        }

        bool resized = false;
        if (snap.resolution_changed) {
            const ServiceResult resize_res = platform_.resize_display();
            if (!resize_res.ok) {
                worker_.request_cancel();
                return ShellOutcome{ShellExitReason::InitFailed, "display_resize", resize_res.code};
            }
            controller.set_viewport(platform_.viewport_width(), platform_.viewport_height());
            controller.set_theme(platform_.read_dark_theme());
            resized = true;
        }

        if (snap.network_resumed) {
            worker_.request_network_reset();
            controller.set_network_connected(platform_.is_network_connected());
            resized = true;
        }

        bool exit_req = false;
        const bool dirty = controller.step(snap, exit_req);
        if (exit_req) {
            return ShellOutcome{ShellExitReason::UserPlus, {}, 0};
        }
        if (dirty || resized) {
            platform_.render(controller.view());
        }
    }
}

} // namespace kaiupdater
