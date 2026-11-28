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

/// Colors follow the Horizon (Switch System Settings) Basic Black and Basic White color sets.
struct ThemePalette {
    RgbaColor background;
    RgbaColor sidebar;
    RgbaColor header_rule;
    RgbaColor list_rule;
    RgbaColor text_primary;
    RgbaColor text_secondary;
    RgbaColor text_faint;
    RgbaColor accent;
    RgbaColor highlight;
    RgbaColor highlight_bg;
    RgbaColor highlight_shadow;
    RgbaColor dialog_bg;
    RgbaColor modal_scrim;
    RgbaColor warning;
    RgbaColor error;
    RgbaColor glyph_bg;
    RgbaColor glyph_fg;
};

struct RenderSurface {
    std::uint8_t* buffer = nullptr;
    std::uint32_t stride = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/// Renders Horizon System Settings-styled KaiUpdater screens into a linear RGBA8 Framebuffer using FreeType + HarfBuzz.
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

    struct DialogItem {
        enum class Kind { Icon, Title, Note, Progress, Gap };
        Kind kind = Kind::Gap;
        std::string text;
        RgbaColor color{};
        char symbol = 0;
        int gap = 0;
    };

    struct Hint {
        char key = 0;
        std::string label;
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
    void draw_text_centered(const RenderSurface& surface,
                            int center_x,
                            int baseline_y,
                            int pixel_size,
                            std::string_view text,
                            RgbaColor color,
                            int max_width) const;
    std::vector<std::string> wrap_text(std::string_view text, int pixel_size, int max_width) const;

    void draw_key_glyph(const RenderSurface& surface, int x, int cy, int diameter, char key, const ThemePalette& pal) const;
    int key_glyph_width(char key, int diameter) const;
    void draw_hints(const RenderSurface& surface, const Rect& footer, const std::vector<Hint>& hints, const ThemePalette& pal) const;
    void draw_dialog_content(const RenderSurface& surface,
                             const Rect& area,
                             const std::vector<DialogItem>& items,
                             const ThemePalette& pal,
                             RgbaColor surface_color,
                             float progress) const;
    void draw_dialog_frame(const RenderSurface& surface, const Rect& box, const ThemePalette& pal) const;
    void draw_dialog_button(const RenderSurface& surface,
                            const Rect& rect,
                            std::string_view label,
                            bool focused,
                            const ThemePalette& pal) const;

    void render_header(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_sidebar(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_list(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_footer(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_modal(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_release_notes(const RenderSurface& surface, const UpdaterView& view, const ThemePalette& pal, const UiLayout& lay) const;
    void render_init_error(const RenderSurface& surface, const UpdaterView& view) const;

    std::uint32_t width_ = 1920;
    std::uint32_t height_ = 1080;
    std::array<FT_Face, static_cast<std::size_t>(FontSlot::Count)> faces_{};
    std::array<hb_font_t*, static_cast<std::size_t>(FontSlot::Count)> hb_fonts_{};
};

} // namespace kaiupdater
