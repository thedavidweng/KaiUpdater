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

struct UiLayout {
    Rect header;
    Rect banner;
    Rect list_area;
    int row_height = 88;
    int row_gap = 10;
    std::size_t visible_rows = 7;
    Rect footer;
    Rect modal_box;
    Rect modal_confirm_btn;
    Rect modal_cancel_btn;
    Rect modal_close_btn;

    Rect row_rect(std::size_t visible_idx) const {
        return Rect{
            list_area.x,
            list_area.y + static_cast<int>(visible_idx) * (row_height + row_gap),
            list_area.w,
            row_height,
        };
    }
};

UiLayout compute_ui_layout(std::uint32_t width, std::uint32_t height, bool has_banner);

} // namespace kaiupdater
