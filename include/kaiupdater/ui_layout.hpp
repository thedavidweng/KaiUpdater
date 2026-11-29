#pragma once

#include <cstddef>
#include <cstdint>

namespace kaiupdater {

struct Rect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;

    bool contains(int px, int py) const {
        return px >= x && py >= y && px < x + w && py < y + h;
    }
};

/// Horizon System Settings proportions authored at 1080p and scaled to the active viewport.
struct UiLayout {
    Rect header;
    Rect sidebar;
    Rect sidebar_tab;
    Rect banner;
    Rect section_header;
    Rect list_area;
    Rect scrollbar_track;
    Rect footer;
    int row_height = 110;
    std::size_t visible_rows = 6;
    Rect modal_box;
    Rect modal_confirm_btn;
    Rect modal_cancel_btn;
    Rect modal_close_btn;
    Rect notes_box;
    Rect notes_close_btn;

    Rect filter_rect(std::size_t index) const;
    static constexpr std::size_t menu_capacity = 5;
    Rect source_menu_item_rect(std::size_t index) const;

    Rect row_rect(std::size_t visible_idx) const {
        return Rect{
            list_area.x,
            list_area.y + static_cast<int>(visible_idx) * row_height,
            list_area.w,
            row_height,
        };
    }
};

/// Scales a 1080p-authored pixel value proportionally for the active viewport height (clamped >= 1).
int scale_px(int px, std::uint32_t viewport_height);

UiLayout compute_ui_layout(std::uint32_t width, std::uint32_t height);

} // namespace kaiupdater
