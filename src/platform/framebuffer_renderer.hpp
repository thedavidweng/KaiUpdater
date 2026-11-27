#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>
#include <hb-ft.h>

#include "kaiupdater/platform_services.hpp"
#include "kaiupdater/ui_layout.hpp"

namespace kaiupdater {

enum class FontSlot : std::size_t {
    Standard = 0,
    ChineseSimplified,
    ExtChineseSimplified,
    ChineseTraditional,
    Korean,
    NintendoExt,
    FallbackThai,
    FallbackSans,
    Count
};

struct RgbaColor {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
    std::uint8_t a = 255;

    constexpr std::uint32_t packed() const {
        return static_cast<std::uint32_t>(r) |
               (static_cast<std::uint32_t>(g) << 8) |
               (static_cast<std::uint32_t>(b) << 16) |
               (static_cast<std::uint32_t>(a) << 24);
    }
};

struct RenderSurface {
    std::uint8_t* buffer = nullptr;
    std::uint32_t stride = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

class FramebufferRenderer {
public:
    ~FramebufferRenderer();

    void set_dimensions(std::uint32_t width, std::uint32_t height);
    void set_font_face(FontSlot slot, FT_Face face);
    void clear_fonts();

    void render(std::uint8_t* buffer, std::uint32_t stride, const UpdaterView& view) const;

private:
    struct ShapedGlyph {
        FT_Face face = nullptr;
        std::uint32_t glyph_index = 0;
        int x_advance = 0;
        int x_offset = 0;
        int y_offset = 0;
    };

    bool has_any_face() const;
    FT_Face find_face_for_cp(std::uint32_t cp, FontSlot& out_slot) const;
    std::vector<ShapedGlyph> shape_text(std::string_view text, int pixel_size) const;
    int measure_text_width(std::string_view text, int pixel_size) const;
    void draw_text(const RenderSurface& surface,
                   int x,
                   int baseline_y,
                   int pixel_size,
                   std::string_view text,
                   RgbaColor color,
                   int max_width = 0) const;
    std::vector<std::string> wrap_text(std::string_view text, int pixel_size, int max_width) const;

    void render_init_error(const RenderSurface& surface, const UpdaterView& view) const;
    void render_modal(const RenderSurface& surface,
                      const UiLayout& layout,
                      const UpdaterView& view) const;

    std::uint32_t width_ = 1920;
    std::uint32_t height_ = 1080;
    std::array<FT_Face, static_cast<std::size_t>(FontSlot::Count)> faces_{};
    std::array<hb_font_t*, static_cast<std::size_t>(FontSlot::Count)> hb_fonts_{};
};

} // namespace kaiupdater
