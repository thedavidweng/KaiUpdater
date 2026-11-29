#include "switch2_platform.hpp"

#include <algorithm>
#include <kaihen.h>
#include <turbojpeg.h>
#include <switch/applets/swkbd.h>

#include "NotoSans-Regular_ttf.h"
#include "NotoSansThai-Regular_ttf.h"

namespace kaiupdater {

namespace {

constexpr std::uint32_t kDefaultWidth = 1920;
constexpr std::uint32_t kDefaultHeight = 1080;
constexpr s64 kFrameSleepNs = 16'000'000;
constexpr int kMaxIconDim = 512;

} // namespace

std::shared_ptr<const DecodedIcon> decode_nro_jpeg_icon(const std::vector<std::uint8_t>& jpeg_bytes) {
    if (jpeg_bytes.empty()) {
        return nullptr;
    }
    tjhandle tj = tjInitDecompress();
    if (!tj) {
        return nullptr;
    }
    int w = 0;
    int h = 0;
    int subsamp = 0;
    int colorspace = 0;
    if (tjDecompressHeader3(tj, jpeg_bytes.data(), static_cast<unsigned long>(jpeg_bytes.size()),
                            &w, &h, &subsamp, &colorspace) != 0 ||
        w <= 0 || h <= 0 || w > kMaxIconDim || h > kMaxIconDim) {
        tjDestroy(tj);
        return nullptr;
    }

    auto icon = std::make_shared<DecodedIcon>();
    icon->width = static_cast<std::uint32_t>(w);
    icon->height = static_cast<std::uint32_t>(h);
    icon->rgba.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u);

    const int rc = tjDecompress2(tj,
                                 jpeg_bytes.data(),
                                 static_cast<unsigned long>(jpeg_bytes.size()),
                                 icon->rgba.data(),
                                 w,
                                 0,
                                 h,
                                 TJPF_RGBA,
                                 TJFLAG_FASTDCT);
    tjDestroy(tj);
    if (rc != 0) {
        return nullptr;
    }
    return icon;
}

void Switch2PlatformServices::on_applet_hook(AppletHookType hook, void* param) {
    auto* self = static_cast<Switch2PlatformServices*>(param);
    if (!self) return;
    switch (hook) {
    case AppletHookType_OnFocusState:
        self->boundary_reset_pending_.store(true, std::memory_order_release);
        break;
    case AppletHookType_OnResume:
        self->boundary_reset_pending_.store(true, std::memory_order_release);
        self->resume_pending_.store(true, std::memory_order_release);
        break;
    case AppletHookType_OnOperationMode:
        self->boundary_reset_pending_.store(true, std::memory_order_release);
        self->operation_mode_changed_pending_.store(true, std::memory_order_release);
        break;
    default:
        break;
    }
}

ServiceResult Switch2PlatformServices::init_exit_lock() {
    const Result rc = appletLockExit();
    return R_SUCCEEDED(rc) ? ServiceResult::success()
                           : ServiceResult::failure(static_cast<std::uint32_t>(rc));
}

void Switch2PlatformServices::exit_exit_lock() {
    appletUnlockExit();
}

ServiceResult Switch2PlatformServices::open_framebuffer() {
    s32 w = 0;
    s32 h = 0;
    if (R_FAILED(appletGetDefaultDisplayResolution(&w, &h)) || w <= 0 || h <= 0) {
        w = static_cast<s32>(kDefaultWidth);
        h = static_cast<s32>(kDefaultHeight);
    }
    Result rc = framebufferCreate(&fb_, nwindowGetDefault(), static_cast<u32>(w), static_cast<u32>(h),
                                  PIXEL_FORMAT_RGBA_8888, 2);
    if (R_FAILED(rc)) {
        return ServiceResult::failure(static_cast<std::uint32_t>(rc));
    }
    rc = framebufferMakeLinear(&fb_);
    if (R_FAILED(rc)) {
        framebufferClose(&fb_);
        return ServiceResult::failure(static_cast<std::uint32_t>(rc));
    }
    fb_initialized_ = true;
    fb_width_ = static_cast<std::uint32_t>(w);
    fb_height_ = static_cast<std::uint32_t>(h);
    renderer_.set_dimensions(fb_width_, fb_height_);
    return ServiceResult::success();
}

void Switch2PlatformServices::close_framebuffer() {
    if (fb_initialized_) {
        framebufferClose(&fb_);
        fb_initialized_ = false;
    }
}

ServiceResult Switch2PlatformServices::init_display() {
    if (R_SUCCEEDED(appletGetDefaultDisplayResolutionChangeEvent(&res_event_))) {
        res_event_initialized_ = true;
    }
    const ServiceResult fb_res = open_framebuffer();
    if (!fb_res.ok && res_event_initialized_) {
        eventClose(&res_event_);
        res_event_initialized_ = false;
    }
    return fb_res;
}

ServiceResult Switch2PlatformServices::resize_display() {
    close_framebuffer();
    return open_framebuffer();
}

void Switch2PlatformServices::exit_display() {
    close_framebuffer();
    if (res_event_initialized_) {
        eventClose(&res_event_);
        res_event_initialized_ = false;
    }
}

ServiceResult Switch2PlatformServices::init_input() {
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&pad_);
    hidSetNpadHandheldActivationMode(HidNpadHandheldActivationMode_Single);
    padUpdate(&pad_);
    was_pad_connected_ = padIsConnected(&pad_);

    if (R_SUCCEEDED(hidSetTouchScreenOutputRanges(static_cast<s32>(kDefaultWidth),
                                                  static_cast<s32>(kDefaultHeight)))) {
        touch_domain_w_ = static_cast<std::int32_t>(kDefaultWidth);
        touch_domain_h_ = static_cast<std::int32_t>(kDefaultHeight);
    } else {
        touch_domain_w_ = 1280;
        touch_domain_h_ = 720;
    }
    hidInitializeTouchScreen();

    HidTouchScreenState initial_touch{};
    if (padGetButtons(&pad_) != 0 ||
        (hidGetTouchScreenStates(&initial_touch, 1) > 0 && initial_touch.count > 0)) {
        boundary_reset_pending_ = true;
    }

    appletHook(&applet_hook_cookie_, &Switch2PlatformServices::on_applet_hook, this);
    hooks_registered_ = true;
    input_initialized_ = true;
    return ServiceResult::success();
}

void Switch2PlatformServices::exit_input() {
    input_initialized_ = false;
    was_pad_connected_ = false;
    if (hooks_registered_) {
        appletUnhook(&applet_hook_cookie_);
        hooks_registered_ = false;
    }
}

ServiceResult Switch2PlatformServices::init_network() {
    SocketInitConfig cfg = *socketGetDefaultInitConfig();
    cfg.num_bsd_sessions = 6;
    cfg.sb_efficiency = 4;
    const Result sock_rc = socketInitialize(&cfg);
    if (R_FAILED(sock_rc)) {
        return ServiceResult::failure(static_cast<std::uint32_t>(sock_rc));
    }
    socket_initialized_ = true;

    if (R_SUCCEEDED(nifmInitialize(NifmServiceType_User))) {
        nifm_initialized_ = true;
    }
    if (!http_client_.init()) {
        exit_network();
        return ServiceResult::failure(1);
    }
    return ServiceResult::success();
}

void Switch2PlatformServices::reset_network() {
    http_client_.reset_network_state();
}

void Switch2PlatformServices::exit_network() {
    http_client_.shutdown();
    if (nifm_initialized_) {
        nifmExit();
        nifm_initialized_ = false;
    }
    if (socket_initialized_) {
        socketExit();
        socket_initialized_ = false;
    }
}

ServiceResult Switch2PlatformServices::init_shared_font() {
    const FT_Error ft_err = FT_Init_FreeType(&ft_library_);
    if (ft_err != 0) {
        return ServiceResult::failure(static_cast<std::uint32_t>(ft_err));
    }

    auto load_face = [this](FontSlot slot, const void* addr, std::size_t size) {
        if (!addr || size == 0) return;
        FT_Face face = nullptr;
        if (FT_New_Memory_Face(ft_library_, static_cast<const FT_Byte*>(addr),
                               static_cast<FT_Long>(size), 0, &face) == 0 && face) {
            ft_faces_[static_cast<std::size_t>(slot)] = face;
            renderer_.set_font_face(slot, face);
        }
    };

    if (R_SUCCEEDED(plInitialize(PlServiceType_User))) {
        pl_initialized_ = true;
        struct Binding { FontSlot slot; PlSharedFontType type; };
        static constexpr Binding kBindings[] = {
            {FontSlot::Standard, PlSharedFontType_Standard},
            {FontSlot::ChineseSimplified, PlSharedFontType_ChineseSimplified},
            {FontSlot::ExtChineseSimplified, PlSharedFontType_ExtChineseSimplified},
            {FontSlot::ChineseTraditional, PlSharedFontType_ChineseTraditional},
            {FontSlot::Korean, PlSharedFontType_KO},
            {FontSlot::NintendoExt, PlSharedFontType_NintendoExt},
        };
        for (const auto& b : kBindings) {
            PlFontData data{};
            if (R_SUCCEEDED(plGetSharedFontByType(&data, b.type))) {
                load_face(b.slot, data.address, data.size);
            }
        }
    }

    load_face(FontSlot::FallbackThai, NotoSansThai_Regular_ttf, NotoSansThai_Regular_ttf_size);
    load_face(FontSlot::FallbackSans, NotoSans_Regular_ttf, NotoSans_Regular_ttf_size);
    return ServiceResult::success();
}

void Switch2PlatformServices::exit_shared_font() {
    renderer_.clear_fonts();
    for (FT_Face& f : ft_faces_) {
        if (f) {
            FT_Done_Face(f);
            f = nullptr;
        }
    }
    if (ft_library_) {
        FT_Done_FreeType(ft_library_);
        ft_library_ = nullptr;
    }
    if (pl_initialized_) {
        plExit();
        pl_initialized_ = false;
    }
}

KaihenRuntimeStatus Switch2PlatformServices::query_kaihen_runtime() {
    KaihenRuntimeStatus out;
    out.queried = true;
    out.compiled_protocol_version = HEN_PROTOCOL_VERSION;

    Service ro{};
    Result rc = kaihenGetRoSession(&ro);
    if (R_FAILED(rc)) {
        out.raw_rc = rc;
        out.status_note = "ldr:ro override unavailable (not launched under kaiHEN hbloader)";
        return out;
    }
    out.ro_session_available = true;

    Service hen{};
    rc = kaihenOpenHomebrewSession(&ro, &hen);
    if (R_FAILED(rc)) {
        out.raw_rc = rc;
        out.status_note = "kaiHEN homebrew session unavailable";
        return out;
    }
    out.hen_session_available = true;

    HenStatus status{};
    rc = henGetStatus(&hen, &status);
    if (R_SUCCEEDED(rc)) {
        out.process_id = status.process_id;
        out.protocol_version = status.protocol_version;
        out.initialization_result = status.initialization_result;
    } else {
        out.raw_rc = rc;
        out.status_note = "kaiHEN status query failed";
    }

    u32 count = 0;
    if (R_SUCCEEDED(henGetPluginCount(&hen, &count))) {
        count = std::min(count, 32u);
        for (u32 i = 0; i < count; ++i) {
            HenPluginName plugin{};
            if (R_SUCCEEDED(henGetPluginName(&hen, i, &plugin))) {
                const auto end = std::ranges::find(plugin.name, '\0');
                out.published_plugins.emplace_back(plugin.name, end);
            }
        }
    }
    serviceClose(&hen);
    return out;
}

bool Switch2PlatformServices::read_dark_theme() {
    ColorSetId id = ColorSetId_Dark;
    if (R_SUCCEEDED(setsysInitialize())) {
        (void)setsysGetColorSetId(&id);
        setsysExit();
    }
    return id != ColorSetId_Light;
}

bool Switch2PlatformServices::is_network_connected() {
    if (!nifm_initialized_) return false;
    NifmInternetConnectionType type = NifmInternetConnectionType_WiFi;
    u32 strength = 0;
    NifmInternetConnectionStatus status = NifmInternetConnectionStatus_ConnectingUnknown1;
    if (R_FAILED(nifmGetInternetConnectionStatus(&type, &strength, &status))) {
        return false;
    }
    return status == NifmInternetConnectionStatus_Connected;
}

SwkbdResult Switch2PlatformServices::prompt_software_keyboard(const SwkbdRequest& request) {
    SwkbdConfig kbd{};
    if (R_FAILED(swkbdCreate(&kbd, 0))) return {};
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, request.header_text.c_str());
    swkbdConfigSetGuideText(&kbd, request.guide_text.c_str());
    swkbdConfigSetInitialText(&kbd, request.initial_text.c_str());
    swkbdConfigSetOkButtonText(&kbd, "Submit");
    swkbdConfigSetLeftOptionalSymbolKey(&kbd, "/");
    swkbdConfigSetRightOptionalSymbolKey(&kbd, "-");
    const auto max_len = std::min<std::size_t>(request.max_len, 500);
    swkbdConfigSetStringLenMax(&kbd, static_cast<u32>(max_len));
    std::array<char, 2001> text{};
    const Result result = swkbdShow(&kbd, text.data(), text.size());
    swkbdClose(&kbd);
    boundary_reset_pending_.store(true, std::memory_order_release);
    if (R_FAILED(result)) return {};
    return {true, text.data()};
}

InputSnapshot Switch2PlatformServices::poll_frame() {
    InputSnapshot snap;
    snap.applet_running = appletMainLoop();

    if (boundary_reset_pending_.exchange(false, std::memory_order_acq_rel)) {
        snap.boundary_reset = true;
    }
    if (resume_pending_.exchange(false, std::memory_order_acq_rel)) {
        snap.network_resumed = true;
    }

    const bool in_focus = (appletGetFocusState() == AppletFocusState_InFocus);
    if (!in_focus) {
        snap.boundary_reset = true;
    }

    if (input_initialized_) {
        padUpdate(&pad_);
        const bool connected = padIsConnected(&pad_);
        if (!was_pad_connected_ && connected) {
            snap.boundary_reset = true;
        }
        was_pad_connected_ = connected;

        if (in_focus) {
            const u64 held = padGetButtons(&pad_);
            snap.up_held = (held & (HidNpadButton_Up | HidNpadButton_StickLUp)) != 0;
            snap.down_held = (held & (HidNpadButton_Down | HidNpadButton_StickLDown)) != 0;
            snap.left_held = (held & (HidNpadButton_Left | HidNpadButton_StickLLeft)) != 0;
            snap.right_held = (held & (HidNpadButton_Right | HidNpadButton_StickLRight)) != 0;
            snap.a_held = (held & HidNpadButton_A) != 0;
            snap.b_held = (held & HidNpadButton_B) != 0;
            snap.x_held = (held & HidNpadButton_X) != 0;
            snap.y_held = (held & HidNpadButton_Y) != 0;
            snap.l_held = (held & HidNpadButton_L) != 0;
            snap.r_held = (held & HidNpadButton_R) != 0;
            snap.minus_held = (held & HidNpadButton_Minus) != 0;
            snap.plus_held = (held & HidNpadButton_Plus) != 0;

            HidTouchScreenState touch{};
            if (hidGetTouchScreenStates(&touch, 1) > 0 && touch.count > 0) {
                const std::int64_t rx = static_cast<std::int64_t>(touch.touches[0].x);
                const std::int64_t ry = static_cast<std::int64_t>(touch.touches[0].y);
                const std::int32_t sx = static_cast<std::int32_t>(
                    std::clamp<std::int64_t>((rx * fb_width_) / touch_domain_w_, 0, fb_width_ - 1));
                const std::int32_t sy = static_cast<std::int32_t>(
                    std::clamp<std::int64_t>((ry * fb_height_) / touch_domain_h_, 0, fb_height_ - 1));
                snap.touch = TouchSample{true, sx, sy};
            }
        }
    }

    bool res_changed = false;
    if (res_event_initialized_ && R_SUCCEEDED(eventWait(&res_event_, 0))) {
        res_changed = true;
    }
    if (operation_mode_changed_pending_.exchange(false, std::memory_order_acq_rel)) {
        s32 nw = 0;
        s32 nh = 0;
        if (R_SUCCEEDED(appletGetDefaultDisplayResolution(&nw, &nh)) && nw > 0 && nh > 0) {
            if (static_cast<std::uint32_t>(nw) != fb_width_ ||
                static_cast<std::uint32_t>(nh) != fb_height_) {
                res_changed = true;
            }
        }
    }
    snap.resolution_changed = res_changed;

    if (snap.applet_running && !snap.plus_held && !snap.resolution_changed) {
        svcSleepThread(kFrameSleepNs);
    }
    return snap;
}

void Switch2PlatformServices::render(const UpdaterView& view) {
    if (!fb_initialized_) return;
    u32 stride = 0;
    auto* pixels = static_cast<std::uint8_t*>(framebufferBegin(&fb_, &stride));
    if (!pixels) return;
    renderer_.render(pixels, stride, view);
    framebufferEnd(&fb_);
}

} // namespace kaiupdater
