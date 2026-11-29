#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include <switch.h>

#include "curl_http_client.hpp"
#include "framebuffer_renderer.hpp"
#include "kaiupdater/platform_services.hpp"

namespace kaiupdater {

std::shared_ptr<const DecodedIcon> decode_nro_jpeg_icon(const std::vector<std::uint8_t>& jpeg_bytes);

class Switch2PlatformServices final : public PlatformServices {
public:
    ServiceResult init_exit_lock() override;
    void exit_exit_lock() override;

    ServiceResult init_display() override;
    ServiceResult resize_display() override;
    void exit_display() override;

    ServiceResult init_input() override;
    void exit_input() override;

    ServiceResult init_network() override;
    void reset_network() override;
    void exit_network() override;

    ServiceResult init_shared_font() override;
    void exit_shared_font() override;

    KaihenRuntimeStatus query_kaihen_runtime() override;
    bool read_dark_theme() override;
    bool is_network_connected() override;

    std::uint32_t viewport_width() const override { return fb_width_; }
    std::uint32_t viewport_height() const override { return fb_height_; }

    InputSnapshot poll_frame() override;
    SwkbdResult prompt_software_keyboard(const SwkbdRequest& request) override;
    void render(const UpdaterView& view) override;

    HttpClient& http_client() { return http_client_; }

private:
    static void on_applet_hook(AppletHookType hook, void* param);
    ServiceResult open_framebuffer();
    void close_framebuffer();

    PadState pad_{};
    bool input_initialized_ = false;
    bool was_pad_connected_ = false;
    std::int32_t touch_domain_w_ = 1280;
    std::int32_t touch_domain_h_ = 720;

    AppletHookCookie applet_hook_cookie_{};
    bool hooks_registered_ = false;
    std::atomic<bool> boundary_reset_pending_{false};
    std::atomic<bool> operation_mode_changed_pending_{false};
    std::atomic<bool> resume_pending_{false};

    Framebuffer fb_{};
    bool fb_initialized_ = false;
    std::uint32_t fb_width_ = 1920;
    std::uint32_t fb_height_ = 1080;

    Event res_event_{};
    bool res_event_initialized_ = false;

    bool socket_initialized_ = false;
    bool nifm_initialized_ = false;
    CurlHttpClient http_client_;

    bool pl_initialized_ = false;
    FT_Library ft_library_ = nullptr;
    std::array<FT_Face, static_cast<std::size_t>(FontSlot::Count)> ft_faces_{};
    FramebufferRenderer renderer_{};
};

} // namespace kaiupdater
