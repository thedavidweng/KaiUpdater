#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "kaiupdater/kaihen_diagnostics.hpp"
#include "kaiupdater/update_planner.hpp"

namespace kaiupdater {

struct TouchSample {
    bool active = false;
    std::int32_t x = 0;
    std::int32_t y = 0;
};

struct InputSnapshot {
    bool applet_running = true;
    bool up_held = false;
    bool down_held = false;
    bool left_held = false;
    bool right_held = false;
    bool a_held = false;
    bool b_held = false;
    bool x_held = false;
    bool y_held = false;
    bool l_held = false;
    bool r_held = false;
    bool minus_held = false;
    bool plus_held = false;
    bool resolution_changed = false;
    bool network_resumed = false;
    bool boundary_reset = false;
    TouchSample touch{};
};

struct ServiceResult {
    bool ok = true;
    std::uint32_t code = 0;

    static constexpr ServiceResult success() { return {true, 0}; }
    static constexpr ServiceResult failure(std::uint32_t err) { return {false, err}; }
};

struct DecodedIcon {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> rgba;
};

using IconDecoderFn = std::function<std::shared_ptr<const DecodedIcon>(const std::vector<std::uint8_t>& jpeg_bytes)>;

struct UiAppRow {
    std::string id;
    std::string name;
    std::string repo;
    std::string target_rel;
    std::string local_version;
    std::string remote_version;
    UpdateStatus status = UpdateStatus::NotChecked;
    std::optional<CatalogAppStatus> catalog_status;
    IdentificationLevel identification_level = IdentificationLevel::Unidentified;
    std::string status_detail;
    std::string release_notes;
    ReleaseFreshness freshness = ReleaseFreshness::Fresh;
    bool protected_target = false;
    bool unauthorized_target = false;
    bool has_cryptographic_verification = false;
    bool from_cache = false;
    bool installed = false;
    bool local_hash_only = false;
    bool show_target_in_list = false;
    bool can_select_asset = false;
    std::shared_ptr<const DecodedIcon> icon;
};

enum class InventoryFilter { All, Updates, UpToDate, Unidentified, Count };
const char* inventory_filter_label(InventoryFilter filter);

enum class ModalKind {
    None,
    ConfirmAction,
    SourceMenu,
    AssetPicker,
    Diagnostics,
    ReleaseNotes,
    LoadingInventory,
    Progress,
    Error,
};

struct UpdaterView {
    std::uint32_t viewport_w = 1920;
    std::uint32_t viewport_h = 1080;
    bool dark_theme = true;
    bool network_connected = false;
    std::string app_version = "0.1.0";
    std::string banner;
    std::string rate_limit_label;
    std::vector<UiAppRow> rows;
    InventoryFilter active_filter = InventoryFilter::All;
    std::size_t total_count = 0;
    std::size_t update_count = 0;
    std::vector<std::string> menu_items;
    std::size_t menu_selected = 0;
    std::size_t selected = 0;
    std::size_t scroll_offset = 0;
    std::size_t visible_rows = 8;

    KaihenDiagnosticsReport kaihen_diagnostics;
    ModalKind modal = ModalKind::None;
    std::string modal_title;
    std::string modal_body;
    std::string modal_confirm_label = "Update";
    bool modal_focus_confirm = true;

    std::uint64_t progress_bytes = 0;
    std::uint64_t progress_total = 0;
    std::size_t progress_step = 0;
    std::size_t progress_steps = 0;
    int notes_scroll = 0;
    bool busy = false;
    bool recovery_required = false;

    bool init_error = false;
    std::string init_error_stage;
    std::uint32_t init_error_code = 0;
};

struct WorkerEvent {
    enum class Kind {
        InventoryProgress,
        InventoryLoaded,
        CheckProgress,
        CheckFinished,
        InstallProgress,
        InstallItemDone,
        BatchFinished,
        NetworkResetDone,
        SourceChanged,
        ReleaseNotesLoaded,
        InventoryChanged,
        KaihenDiagnosticsLoaded,
    };
    Kind kind = Kind::InventoryLoaded;
    std::size_t index = 0;
    std::size_t total_count = 0;
    std::uint64_t bytes = 0;
    std::uint64_t total_bytes = 0;
    bool ok = false;
    bool cancelled = false;
    std::string text;
    std::string rate_limit_label;
    std::vector<ManagedAppStatus> apps;
    std::vector<std::shared_ptr<const DecodedIcon>> icons;
    ManagedAppStatus single_app;
    std::size_t succeeded = 0;
    std::size_t failed = 0;
    bool recovery_required = false;
    std::optional<KaihenSdDiagnostics> kaihen_sd{};
    std::optional<std::size_t> focus_index{};
};

class WorkerBackend {
public:
    virtual ~WorkerBackend() = default;

    virtual void start_load_inventory() = 0;
    virtual void start_check_all(bool force_refresh) = 0;
    virtual void start_install_indices(std::vector<std::size_t> indices) = 0;
    virtual void start_batch_install(std::vector<std::size_t> indices) { start_install_indices(std::move(indices)); }
    virtual void start_confirm_source(std::size_t, std::string) {}
    virtual void start_bind_source(std::size_t, std::string) {}
    virtual void start_restore_upstream(std::size_t) {}
    virtual void start_add_app(std::string) {}
    virtual void start_toggle_custom_channel(std::size_t) {}
    virtual void start_unbind_source(std::size_t) {}
    virtual void start_toggle_manual_update(std::size_t) {}
    virtual void start_select_asset(std::size_t, std::string) {}
    virtual void start_release_notes(std::size_t) {}
    virtual void start_kaihen_diagnostics() {}
    virtual void request_network_reset() = 0;
    virtual void request_cancel() = 0;
    virtual void shutdown() = 0;
    virtual void poll_events(std::vector<WorkerEvent>& out_events) = 0;
};

struct SwkbdRequest {
    std::string header_text;
    std::string guide_text;
    std::string initial_text;
    std::size_t max_len = 256;
};

struct SwkbdResult {
    bool submitted = false;
    std::string text;
};

class PlatformServices {
public:
    virtual ~PlatformServices() = default;

    virtual ServiceResult init_exit_lock() = 0;
    virtual void exit_exit_lock() = 0;

    virtual ServiceResult init_display() = 0;
    virtual ServiceResult resize_display() = 0;
    virtual void exit_display() = 0;

    virtual ServiceResult init_input() = 0;
    virtual void exit_input() = 0;

    virtual ServiceResult init_network() = 0;
    virtual void reset_network() = 0;
    virtual void exit_network() = 0;

    virtual ServiceResult init_shared_font() = 0;
    virtual void exit_shared_font() = 0;

    virtual KaihenRuntimeStatus query_kaihen_runtime() { return {}; }
    virtual bool read_dark_theme() = 0;
    virtual bool is_network_connected() = 0;

    virtual std::uint32_t viewport_width() const = 0;
    virtual std::uint32_t viewport_height() const = 0;

    virtual InputSnapshot poll_frame() = 0;
    virtual SwkbdResult prompt_software_keyboard(const SwkbdRequest&) { return {}; }
    virtual void render(const UpdaterView& view) = 0;
};

} // namespace kaiupdater
