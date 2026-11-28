#include "framebuffer_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace kaiupdater {

namespace {

struct ThemePalette {
    RgbaColor bg;
    RgbaColor header_bg;
    RgbaColor card_bg;
    RgbaColor card_selected;
    RgbaColor border;
    RgbaColor accent;
    RgbaColor text;
    RgbaColor muted;
    RgbaColor green;
    RgbaColor amber;
    RgbaColor red;
    RgbaColor blue;
    RgbaColor modal_bg;
    RgbaColor scrim;
};

ThemePalette get_palette(bool dark) {
    if (dark) {
        return {
            {18, 22, 30, 255},
            {26, 32, 44, 255},
            {30, 37, 50, 255},
            {42, 54, 74, 255},
            {62, 74, 98, 255},
            {56, 189, 248, 255},
            {241, 245, 249, 255},
            {148, 163, 184, 255},
            {52, 211, 153, 255},
            {251, 191, 36, 255},
            {248, 113, 113, 255},
            {96, 165, 250, 255},
            {24, 30, 42, 255},
            {0, 0, 0, 165},
        };
    }
    return {
        {241, 245, 249, 255},
        {255, 255, 255, 255},
        {255, 255, 255, 255},
        {224, 242, 254, 255},
        {203, 213, 225, 255},
        {2, 132, 199, 255},
        {15, 23, 42, 255},
        {100, 116, 139, 255},
        {16, 185, 129, 255},
        {217, 119, 6, 255},
        {220, 38, 38, 255},
        {37, 99, 235, 255},
        {255, 255, 255, 255},
        {15, 23, 42, 140},
    };
}

RgbaColor status_color(UpdateStatus st, const ThemePalette& pal) {
    switch (st) {
    case UpdateStatus::UpdateAvailable: return pal.blue;
    case UpdateStatus::AssetChanged: return pal.amber;
    case UpdateStatus::UpToDate: return pal.green;
    case UpdateStatus::NotInstalled: return pal.accent;
    case UpdateStatus::LocalNewer:
    case UpdateStatus::UnknownVersion:
    case UpdateStatus::UnsupportedPackageType: return pal.amber;
    case UpdateStatus::AmbiguousAsset:
    case UpdateStatus::MissingChecksumManifest:
    case UpdateStatus::UnauthorizedTarget:
    case UpdateStatus::RateLimited:
    case UpdateStatus::CheckError: return pal.red;
    case UpdateStatus::NotChecked: return pal.muted;
    }
    return pal.muted;
}

void fill_rect(const RenderSurface& s, int x, int y, int w, int h, RgbaColor c) {
    const int x0 = std::max(0, x);
    const int y0 = std::max(0, y);
    const int x1 = std::min(static_cast<int>(s.width), x + w);
    const int y1 = std::min(static_cast<int>(s.height), y + h);
    if (x0 >= x1 || y0 >= y1) return;

    if (c.a == 255) {
        const std::uint32_t px = c.packed();
        for (int py = y0; py < y1; ++py) {
            auto* row = reinterpret_cast<std::uint32_t*>(
                s.buffer + static_cast<std::size_t>(py) * s.stride);
            for (int p = x0; p < x1; ++p) row[p] = px;
        }
        return;
    }
    const std::uint32_t a = c.a;
    const std::uint32_t inv = 255u - a;
    for (int py = y0; py < y1; ++py) {
        auto* row = s.buffer + static_cast<std::size_t>(py) * s.stride;
        for (int p = x0; p < x1; ++p) {
            auto* dst = row + static_cast<std::size_t>(p) * 4;
            dst[0] = static_cast<std::uint8_t>((dst[0] * inv + c.r * a) / 255u);
            dst[1] = static_cast<std::uint8_t>((dst[1] * inv + c.g * a) / 255u);
            dst[2] = static_cast<std::uint8_t>((dst[2] * inv + c.b * a) / 255u);
            dst[3] = 255;
        }
    }
}

void fill_rect(const RenderSurface& s, const Rect& r, RgbaColor c) {
    fill_rect(s, r.x, r.y, r.w, r.h, c);
}

void stroke_rect(const RenderSurface& s, const Rect& r, int t, RgbaColor c) {
    fill_rect(s, r.x, r.y, r.w, t, c);
    fill_rect(s, r.x, r.y + r.h - t, r.w, t, c);
    fill_rect(s, r.x, r.y, t, r.h, c);
    fill_rect(s, r.x + r.w - t, r.y, t, r.h, c);
}

void blend_pixel(const RenderSurface& s, int x, int y, RgbaColor c, std::uint8_t cov) {
    if (x < 0 || y < 0 || x >= static_cast<int>(s.width) || y >= static_cast<int>(s.height) || cov == 0) {
        return;
    }
    const std::uint32_t a = (static_cast<std::uint32_t>(cov) * c.a + 127u) / 255u;
    if (a == 0) return;
    auto* dst = s.buffer + static_cast<std::size_t>(y) * s.stride + static_cast<std::size_t>(x) * 4;
    if (a == 255) {
        dst[0] = c.r;
        dst[1] = c.g;
        dst[2] = c.b;
        dst[3] = 255;
        return;
    }
    const std::uint32_t inv = 255u - a;
    dst[0] = static_cast<std::uint8_t>((dst[0] * inv + c.r * a) / 255u);
    dst[1] = static_cast<std::uint8_t>((dst[1] * inv + c.g * a) / 255u);
    dst[2] = static_cast<std::uint8_t>((dst[2] * inv + c.b * a) / 255u);
    dst[3] = 255;
}

void blit_icon_scaled(const RenderSurface& s, const DecodedIcon& icon, const Rect& dst) {
    if (icon.width == 0 || icon.height == 0 || icon.rgba.size() < icon.width * icon.height * 4) {
        return;
    }
    for (int dy = 0; dy < dst.h; ++dy) {
        const std::uint32_t sy = static_cast<std::uint32_t>(dy) * icon.height / static_cast<std::uint32_t>(dst.h);
        for (int dx = 0; dx < dst.w; ++dx) {
            const std::uint32_t sx = static_cast<std::uint32_t>(dx) * icon.width / static_cast<std::uint32_t>(dst.w);
            const std::size_t off = (static_cast<std::size_t>(sy) * icon.width + sx) * 4;
            const RgbaColor c{icon.rgba[off], icon.rgba[off + 1], icon.rgba[off + 2], icon.rgba[off + 3]};
            blend_pixel(s, dst.x + dx, dst.y + dy, c, 255);
        }
    }
}

std::uint32_t decode_utf8(std::string_view s, std::size_t& idx) {
    const auto b0 = static_cast<std::uint8_t>(s[idx]);
    if (b0 < 0x80) { ++idx; return b0; }
    if ((b0 & 0xE0) == 0xC0 && idx + 1 < s.size()) {
        const std::uint32_t cp = ((b0 & 0x1Fu) << 6) | (static_cast<std::uint8_t>(s[idx + 1]) & 0x3Fu);
        idx += 2;
        return cp;
    }
    if ((b0 & 0xF0) == 0xE0 && idx + 2 < s.size()) {
        const std::uint32_t cp = ((b0 & 0x0Fu) << 12) |
                                 ((static_cast<std::uint8_t>(s[idx + 1]) & 0x3Fu) << 6) |
                                 (static_cast<std::uint8_t>(s[idx + 2]) & 0x3Fu);
        idx += 3;
        return cp;
    }
    if ((b0 & 0xF8) == 0xF0 && idx + 3 < s.size()) {
        const std::uint32_t cp = ((b0 & 0x07u) << 18) |
                                 ((static_cast<std::uint8_t>(s[idx + 1]) & 0x3Fu) << 12) |
                                 ((static_cast<std::uint8_t>(s[idx + 2]) & 0x3Fu) << 6) |
                                 (static_cast<std::uint8_t>(s[idx + 3]) & 0x3Fu);
        idx += 4;
        return cp;
    }
    ++idx;
    return 0xFFFDu;
}

const std::uint8_t* fallback_glyph_5x7(char ch) {
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    struct Entry { char ch; std::uint8_t cols[5]; };
    static constexpr Entry kTable[] = {
        {' ', {0x00, 0x00, 0x00, 0x00, 0x00}},
        {'-', {0x08, 0x08, 0x08, 0x08, 0x08}},
        {'.', {0x00, 0x60, 0x60, 0x00, 0x00}},
        {':', {0x00, 0x36, 0x36, 0x00, 0x00}},
        {'+', {0x08, 0x08, 0x3E, 0x08, 0x08}},
        {'0', {0x3E, 0x51, 0x49, 0x45, 0x3E}}, {'1', {0x00, 0x42, 0x7F, 0x40, 0x00}},
        {'2', {0x42, 0x61, 0x51, 0x49, 0x46}}, {'3', {0x21, 0x41, 0x45, 0x4B, 0x31}},
        {'4', {0x18, 0x14, 0x12, 0x7F, 0x10}}, {'5', {0x27, 0x45, 0x45, 0x45, 0x39}},
        {'6', {0x3C, 0x4A, 0x49, 0x49, 0x30}}, {'7', {0x01, 0x71, 0x09, 0x05, 0x03}},
        {'8', {0x36, 0x49, 0x49, 0x49, 0x36}}, {'9', {0x06, 0x49, 0x49, 0x29, 0x1E}},
        {'A', {0x7E, 0x11, 0x11, 0x11, 0x7E}}, {'B', {0x7F, 0x49, 0x49, 0x49, 0x36}},
        {'C', {0x3E, 0x41, 0x41, 0x41, 0x22}}, {'D', {0x7F, 0x41, 0x41, 0x22, 0x1C}},
        {'E', {0x7F, 0x49, 0x49, 0x49, 0x41}}, {'F', {0x7F, 0x09, 0x09, 0x09, 0x01}},
        {'G', {0x3E, 0x41, 0x49, 0x49, 0x7A}}, {'H', {0x7F, 0x08, 0x08, 0x08, 0x7F}},
        {'I', {0x00, 0x41, 0x7F, 0x41, 0x00}}, {'K', {0x7F, 0x08, 0x14, 0x22, 0x41}},
        {'L', {0x7F, 0x40, 0x40, 0x40, 0x40}}, {'M', {0x7F, 0x02, 0x0C, 0x02, 0x7F}},
        {'N', {0x7F, 0x04, 0x08, 0x10, 0x7F}}, {'O', {0x3E, 0x41, 0x41, 0x41, 0x3E}},
        {'P', {0x7F, 0x09, 0x09, 0x09, 0x06}}, {'R', {0x7F, 0x09, 0x19, 0x29, 0x46}},
        {'S', {0x46, 0x49, 0x49, 0x49, 0x31}}, {'T', {0x01, 0x01, 0x7F, 0x01, 0x01}},
        {'U', {0x3F, 0x40, 0x40, 0x40, 0x3F}}, {'X', {0x63, 0x14, 0x08, 0x14, 0x63}},
    };
    static constexpr std::uint8_t kBox[5] = {0x7F, 0x41, 0x41, 0x41, 0x7F};
    for (const auto& e : kTable) {
        if (e.ch == ch) return e.cols;
    }
    return kBox;
}

void draw_text_fallback(const RenderSurface& s, int x, int y, int scale, std::string_view text, RgbaColor c) {
    int px = x;
    const int sc = std::max(2, scale);
    for (char ch : text) {
        const std::uint8_t* cols = fallback_glyph_5x7(ch);
        for (int col = 0; col < 5; ++col) {
            for (int row = 0; row < 7; ++row) {
                if ((cols[col] & (1u << row)) != 0) {
                    fill_rect(s, px + col * sc, y + row * sc, sc, sc, c);
                }
            }
        }
        px += 6 * sc;
    }
}

std::string format_bytes(std::uint64_t b) {
    char buf[48];
    if (b >= 1024u * 1024u) {
        std::snprintf(buf, sizeof(buf), "%.2f MiB", static_cast<double>(b) / (1024.0 * 1024.0));
    } else if (b >= 1024u) {
        std::snprintf(buf, sizeof(buf), "%.1f KiB", static_cast<double>(b) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    }
    return std::string(buf);
}

} // namespace

FramebufferRenderer::~FramebufferRenderer() {
    clear_fonts();
}

void FramebufferRenderer::set_dimensions(std::uint32_t width, std::uint32_t height) {
    width_ = width;
    height_ = height;
}

void FramebufferRenderer::set_font_face(FontSlot slot, FT_Face face) {
    const std::size_t idx = static_cast<std::size_t>(slot);
    if (idx >= faces_.size()) return;
    if (hb_fonts_[idx]) {
        hb_font_destroy(hb_fonts_[idx]);
        hb_fonts_[idx] = nullptr;
    }
    faces_[idx] = face;
    if (face) {
        hb_fonts_[idx] = hb_ft_font_create_referenced(face);
    }
}

void FramebufferRenderer::clear_fonts() {
    for (auto*& hbf : hb_fonts_) {
        if (hbf) {
            hb_font_destroy(hbf);
            hbf = nullptr;
        }
    }
    faces_.fill(nullptr);
}

bool FramebufferRenderer::has_any_face() const {
    for (FT_Face f : faces_) {
        if (f) return true;
    }
    return false;
}

FT_Face FramebufferRenderer::find_face_for_cp(std::uint32_t cp, FontSlot& out_slot) const {
    static constexpr FontSlot kOrder[] = {
        FontSlot::Standard,
        FontSlot::FallbackSans,
        FontSlot::ChineseSimplified,
        FontSlot::ExtChineseSimplified,
        FontSlot::ChineseTraditional,
        FontSlot::Korean,
        FontSlot::FallbackThai,
        FontSlot::NintendoExt,
    };
    for (FontSlot slot : kOrder) {
        FT_Face f = faces_[static_cast<std::size_t>(slot)];
        if (f && FT_Get_Char_Index(f, cp) != 0) {
            out_slot = slot;
            return f;
        }
    }
    for (FontSlot slot : kOrder) {
        FT_Face f = faces_[static_cast<std::size_t>(slot)];
        if (f) {
            out_slot = slot;
            return f;
        }
    }
    return nullptr;
}

std::vector<FramebufferRenderer::ShapedGlyph> FramebufferRenderer::shape_text(
    std::string_view text, int pixel_size) const {
    std::vector<ShapedGlyph> out;
    if (text.empty() || !has_any_face()) return out;

    // Group contiguous codepoints sharing the same font slot for HarfBuzz shaping.
    std::size_t i = 0;
    while (i < text.size()) {
        const std::size_t run_start = i;
        FontSlot run_slot = FontSlot::Standard;
        const std::uint32_t first_cp = decode_utf8(text, i);
        FT_Face run_face = find_face_for_cp(first_cp, run_slot);
        if (!run_face) continue;

        while (i < text.size()) {
            const std::size_t next_i = i;
            FontSlot next_slot = run_slot;
            const std::uint32_t cp = decode_utf8(text, i);
            FT_Face next_face = find_face_for_cp(cp, next_slot);
            if (next_face != run_face) {
                i = next_i;
                break;
            }
        }

        const std::size_t slot_idx = static_cast<std::size_t>(run_slot);
        FT_Set_Pixel_Sizes(run_face, 0, static_cast<FT_UInt>(pixel_size));
        hb_font_t* hbf = hb_fonts_[slot_idx];
        if (!hbf) continue;
        hb_ft_font_changed(hbf);

        hb_buffer_t* buf = hb_buffer_create();
        hb_buffer_add_utf8(buf, text.data() + run_start, static_cast<int>(i - run_start), 0, -1);
        hb_buffer_guess_segment_properties(buf);
        hb_shape(hbf, buf, nullptr, 0);

        unsigned count = 0;
        const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(buf, &count);
        const hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(buf, &count);
        for (unsigned g = 0; g < count; ++g) {
            out.push_back({
                run_face,
                infos[g].codepoint,
                pos[g].x_advance >> 6,
                pos[g].x_offset >> 6,
                pos[g].y_offset >> 6,
            });
        }
        hb_buffer_destroy(buf);
    }
    return out;
}

int FramebufferRenderer::measure_text_width(std::string_view text, int pixel_size) const {
    const auto glyphs = shape_text(text, pixel_size);
    int w = 0;
    for (const auto& g : glyphs) w += g.x_advance;
    return w;
}

void FramebufferRenderer::draw_text(const RenderSurface& surface,
                                    int x,
                                    int baseline_y,
                                    int pixel_size,
                                    std::string_view text,
                                    RgbaColor color,
                                    int max_width) const {
    if (!has_any_face()) {
        draw_text_fallback(surface, x, baseline_y - pixel_size / 2, std::max(2, pixel_size / 10), text, color);
        return;
    }
    const auto glyphs = shape_text(text, pixel_size);
    int pen_x = x;
    for (const auto& g : glyphs) {
        if (max_width > 0 && (pen_x - x + g.x_advance) > max_width) {
            break;
        }
        if (g.glyph_index != 0 &&
            FT_Load_Glyph(g.face, g.glyph_index, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP) == 0 &&
            g.face->glyph->bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
            const FT_GlyphSlot slot = g.face->glyph;
            const int gx = pen_x + g.x_offset + slot->bitmap_left;
            const int gy = baseline_y - g.y_offset - slot->bitmap_top;
            for (unsigned row = 0; row < slot->bitmap.rows; ++row) {
                const auto* src = slot->bitmap.buffer + row * static_cast<unsigned>(slot->bitmap.pitch);
                for (unsigned col = 0; col < slot->bitmap.width; ++col) {
                    if (src[col] > 0) {
                        blend_pixel(surface, gx + static_cast<int>(col), gy + static_cast<int>(row), color, src[col]);
                    }
                }
            }
        }
        pen_x += g.x_advance;
    }
}

std::vector<std::string> FramebufferRenderer::wrap_text(std::string_view text,
                                                        int pixel_size,
                                                        int max_width) const {
    std::vector<std::string> lines;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view para = (nl == std::string_view::npos)
            ? text.substr(pos)
            : text.substr(pos, nl - pos);

        if (para.empty()) {
            lines.emplace_back();
        } else {
            std::string current;
            std::size_t wpos = 0;
            while (wpos < para.size()) {
                const std::size_t sp = para.find(' ', wpos);
                const std::string_view word = (sp == std::string_view::npos)
                    ? para.substr(wpos)
                    : para.substr(wpos, sp - wpos);
                std::string candidate = current.empty() ? std::string(word) : (current + " " + std::string(word));
                if (!current.empty() && measure_text_width(candidate, pixel_size) > max_width) {
                    lines.push_back(std::move(current));
                    current = std::string(word);
                } else {
                    current = std::move(candidate);
                }
                if (sp == std::string_view::npos) break;
                wpos = sp + 1;
            }
            if (!current.empty()) lines.push_back(std::move(current));
        }

        if (nl == std::string_view::npos) break;
        pos = nl + 1;
    }
    return lines;
}

void FramebufferRenderer::render_init_error(const RenderSurface& s, const UpdaterView& view) const {
    const ThemePalette pal = get_palette(true);
    fill_rect(s, 0, 0, static_cast<int>(s.width), static_cast<int>(s.height), pal.bg);
    char msg[128];
    std::snprintf(msg, sizeof(msg), "INIT FAILED: %s (0x%X)",
                  view.init_error_stage.c_str(), view.init_error_code);
    draw_text_fallback(s, 80, 140, 4, "KAIUPDATER", pal.accent);
    draw_text_fallback(s, 80, 220, 3, msg, pal.red);
    draw_text_fallback(s, 80, 300, 3, "PRESS + TO EXIT", pal.text);
}

void FramebufferRenderer::render_modal(const RenderSurface& s,
                                       const UiLayout& layout,
                                       const UpdaterView& view) const {
    const ThemePalette pal = get_palette(view.dark_theme);
    const float sy = static_cast<float>(s.height) / 1080.f;
    const int title_px = std::max(22, static_cast<int>(32.f * sy));
    const int body_px = std::max(17, static_cast<int>(24.f * sy));
    const int pad = std::max(22, static_cast<int>(32.f * sy));

    fill_rect(s, 0, 0, static_cast<int>(s.width), static_cast<int>(s.height), pal.scrim);
    fill_rect(s, layout.modal_box, pal.modal_bg);
    stroke_rect(s, layout.modal_box, 2, pal.border);

    draw_text(s, layout.modal_box.x + pad, layout.modal_box.y + pad + title_px,
              title_px, view.modal_title, pal.text, layout.modal_box.w - 2 * pad);

    const int body_top = layout.modal_box.y + pad + title_px + 22;
    const int body_bottom = layout.modal_confirm_btn.y - 18;
    const int line_h = body_px + 8;
    const auto lines = wrap_text(view.modal_body, body_px, layout.modal_box.w - 2 * pad);
    const std::size_t start_line = view.modal == ModalKind::ReleaseNotes
        ? std::min<std::size_t>(static_cast<std::size_t>(std::max(0, view.notes_scroll)),
                                lines.empty() ? 0 : lines.size() - 1)
        : 0;

    int y = body_top + body_px;
    for (std::size_t i = start_line; i < lines.size() && y <= body_bottom; ++i) {
        draw_text(s, layout.modal_box.x + pad, y, body_px, lines[i], pal.muted,
                  layout.modal_box.w - 2 * pad);
        y += line_h;
    }

    if (view.modal == ModalKind::Progress) {
        const Rect bar_bg{layout.modal_box.x + pad, body_top + line_h * 2,
                          layout.modal_box.w - 2 * pad, std::max(18, static_cast<int>(24.f * sy))};
        fill_rect(s, bar_bg, pal.header_bg);
        stroke_rect(s, bar_bg, 1, pal.border);
        if (view.progress_total > 0) {
            const float frac = std::min(1.f, static_cast<float>(view.progress_bytes) /
                                                 static_cast<float>(view.progress_total));
            fill_rect(s, bar_bg.x + 2, bar_bg.y + 2,
                      static_cast<int>((bar_bg.w - 4) * frac), bar_bg.h - 4, pal.accent);
        }
        const std::string stats = format_bytes(view.progress_bytes) +
            (view.progress_total > 0 ? (" / " + format_bytes(view.progress_total)) : "");
        draw_text(s, bar_bg.x, bar_bg.y + bar_bg.h + body_px + 10, body_px, stats, pal.text);
        draw_text(s, layout.modal_close_btn.x, layout.modal_close_btn.y + layout.modal_close_btn.h / 2 + body_px / 3,
                  body_px, "[B] Cancel", pal.amber);
        return;
    }

    if (view.modal == ModalKind::ConfirmAction) {
        auto draw_btn = [&](const Rect& r, std::string_view label, bool focused, RgbaColor bg_focus) {
            fill_rect(s, r, focused ? bg_focus : pal.card_bg);
            stroke_rect(s, r, focused ? 2 : 1, focused ? pal.text : pal.border);
            const int tw = measure_text_width(label, body_px);
            draw_text(s, r.x + std::max(8, (r.w - tw) / 2), r.y + (r.h + body_px * 7 / 10) / 2,
                      body_px, label, focused ? RgbaColor{15, 23, 42, 255} : pal.text, r.w - 16);
        };
        draw_btn(layout.modal_cancel_btn, "Cancel", !view.modal_focus_confirm, pal.muted);
        draw_btn(layout.modal_confirm_btn, view.modal_confirm_label, view.modal_focus_confirm, pal.accent);
        return;
    }

    fill_rect(s, layout.modal_close_btn, pal.card_selected);
    stroke_rect(s, layout.modal_close_btn, 2, pal.accent);
    const std::string close_lbl = (view.modal == ModalKind::ReleaseNotes)
        ? "D-Pad Scroll   [B] Close" : "[B] Close";
    const int tw = measure_text_width(close_lbl, body_px);
    draw_text(s, layout.modal_close_btn.x + std::max(8, (layout.modal_close_btn.w - tw) / 2),
              layout.modal_close_btn.y + (layout.modal_close_btn.h + body_px * 7 / 10) / 2,
              body_px, close_lbl, pal.text, layout.modal_close_btn.w - 16);
}

void FramebufferRenderer::render(std::uint8_t* buffer,
                                 std::uint32_t stride,
                                 const UpdaterView& view) const {
    if (!buffer || width_ == 0 || height_ == 0) return;
    const RenderSurface s{buffer, stride, width_, height_};
    if (view.init_error) {
        render_init_error(s, view);
        return;
    }

    const ThemePalette pal = get_palette(view.dark_theme);
    const UiLayout layout = compute_ui_layout(width_, height_, !view.banner.empty());
    const float sy = static_cast<float>(height_) / 1080.f;
    const int title_px = std::max(24, static_cast<int>(36.f * sy));
    const int row_title_px = std::max(18, static_cast<int>(26.f * sy));
    const int sub_px = std::max(15, static_cast<int>(20.f * sy));
    const int pad_x = layout.list_area.x;

    fill_rect(s, 0, 0, static_cast<int>(width_), static_cast<int>(height_), pal.bg);

    // Header
    fill_rect(s, layout.header, pal.header_bg);
    fill_rect(s, 0, layout.header.h - 2, static_cast<int>(width_), 2, pal.border);
    draw_text(s, pad_x, layout.header.h / 2 + title_px / 3, title_px,
              "KaiUpdater  v" + view.app_version, pal.text);

    const std::string net_text = view.network_connected ? "Network: Online" : "Network: Offline";
    const std::string right_hdr = view.rate_limit_label.empty()
        ? net_text
        : (view.rate_limit_label + "   |   " + net_text);
    const int rw = measure_text_width(right_hdr, sub_px);
    draw_text(s, static_cast<int>(width_) - pad_x - rw, layout.header.h / 2 + sub_px / 3,
              sub_px, right_hdr, view.network_connected ? pal.green : pal.amber);

    // Banner
    if (!view.banner.empty()) {
        fill_rect(s, layout.banner, pal.card_bg);
        stroke_rect(s, layout.banner, 1, view.recovery_required ? pal.red : pal.border);
        draw_text(s, layout.banner.x + 16,
                  layout.banner.y + (layout.banner.h + sub_px * 7 / 10) / 2,
                  sub_px, view.banner, view.recovery_required ? pal.red : pal.accent,
                  layout.banner.w - 32);
    }

    // Empty state or app rows
    if (view.rows.empty()) {
        draw_text(s, pad_x, layout.list_area.y + 60, row_title_px,
                  "No configured repositories loaded.", pal.muted);
    } else {
        for (std::size_t vi = 0; vi < layout.visible_rows; ++vi) {
            const std::size_t idx = view.scroll_offset + vi;
            if (idx >= view.rows.size()) break;
            const auto& row = view.rows[idx];
            const Rect r = layout.row_rect(vi);
            const bool selected = (idx == view.selected);

            fill_rect(s, r, selected ? pal.card_selected : pal.card_bg);
            stroke_rect(s, r, selected ? 2 : 1, selected ? pal.accent : pal.border);

            const int icon_sz = std::max(44, r.h - 20);
            const Rect icon_rect{r.x + 14, r.y + (r.h - icon_sz) / 2, icon_sz, icon_sz};
            if (row.icon && !row.icon->rgba.empty()) {
                blit_icon_scaled(s, *row.icon, icon_rect);
            } else {
                fill_rect(s, icon_rect, pal.header_bg);
                stroke_rect(s, icon_rect, 1, pal.border);
            }

            const int text_x = icon_rect.x + icon_rect.w + 18;
            const int pill_w = std::max(180, static_cast<int>(240.f * sy));
            const int text_max_w = std::max(160, r.w - (text_x - r.x) - pill_w - 32);

            draw_text(s, text_x, r.y + r.h / 2 - 4, row_title_px, row.name, pal.text, text_max_w);
            const std::string ver_line = row.repo + "   |   Local: " +
                (row.local_version.empty() ? "None" : row.local_version) +
                (row.remote_version.empty() ? "" : ("   ->   Remote: " + row.remote_version));
            draw_text(s, text_x, r.y + r.h / 2 + sub_px + 6, sub_px, ver_line, pal.muted, text_max_w);

            const RgbaColor st_col = status_color(row.status, pal);
            const Rect pill{r.x + r.w - pill_w - 16, r.y + (r.h - std::max(34, r.h / 2)) / 2,
                            pill_w, std::max(34, r.h / 2)};
            fill_rect(s, pill, pal.header_bg);
            stroke_rect(s, pill, 1, st_col);
            const char* lbl = update_status_label(row.status);
            const int lw = measure_text_width(lbl, sub_px);
            draw_text(s, pill.x + std::max(8, (pill.w - lw) / 2),
                      pill.y + (pill.h + sub_px * 7 / 10) / 2,
                      sub_px, lbl, st_col, pill.w - 16);
        }
    }

    // Footer hints
    fill_rect(s, layout.footer, pal.header_bg);
    fill_rect(s, 0, layout.footer.y, static_cast<int>(width_), 2, pal.border);
    draw_text(s, pad_x, layout.footer.y + (layout.footer.h + sub_px * 7 / 10) / 2, sub_px,
              "(A) Update / Details    (X) Check All    (Y) Update All    (L/R) Release Notes    (B) Cancel    (+) Exit",
              pal.text, static_cast<int>(width_) - 2 * pad_x);

    if (view.modal != ModalKind::None) {
        render_modal(s, layout, view);
    }
}

} // namespace kaiupdater
