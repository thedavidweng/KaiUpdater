#include "kaiupdater/ui_layout.hpp"

#include <algorithm>

namespace kaiupdater {

UiLayout compute_ui_layout(std::uint32_t width, std::uint32_t height, bool has_banner) {
    UiLayout l;
    const int w = static_cast<int>(width);
    const int h = static_cast<int>(height);
    const float sy = static_cast<float>(h) / 1080.f;
    const int pad_x = std::max(28, static_cast<int>(64.f * sy));
    const int header_h = std::max(72, static_cast<int>(108.f * sy));
    const int footer_h = std::max(56, static_cast<int>(82.f * sy));
    const int banner_h = has_banner ? std::max(38, static_cast<int>(52.f * sy)) : 0;

    l.header = Rect{0, 0, w, header_h};
    l.banner = Rect{pad_x, header_h + 10, w - 2 * pad_x, banner_h};
    l.footer = Rect{0, h - footer_h, w, footer_h};

    const int list_top = header_h + (has_banner ? banner_h + 24 : 18);
    const int list_bottom = l.footer.y - 14;
    l.list_area = Rect{pad_x, list_top, w - 2 * pad_x, std::max(100, list_bottom - list_top)};

    l.row_gap = std::max(6, static_cast<int>(10.f * sy));
    l.row_height = std::max(64, static_cast<int>(94.f * sy));
    const int pitch = l.row_height + l.row_gap;
    l.visible_rows = static_cast<std::size_t>(std::max(1, (l.list_area.h + l.row_gap) / pitch));

    const int mw = std::min(w - 2 * pad_x, std::max(640, static_cast<int>(980.f * sy)));
    const int mh = std::min(h - 2 * pad_x, std::max(380, static_cast<int>(580.f * sy)));
    l.modal_box = Rect{(w - mw) / 2, (h - mh) / 2, mw, mh};

    const int btn_w = std::max(180, static_cast<int>(240.f * sy));
    const int btn_h = std::max(46, static_cast<int>(64.f * sy));
    const int btn_y = l.modal_box.y + l.modal_box.h - btn_h - std::max(20, static_cast<int>(30.f * sy));
    const int gap = std::max(18, static_cast<int>(28.f * sy));
    l.modal_cancel_btn = Rect{l.modal_box.x + l.modal_box.w / 2 - btn_w - gap / 2, btn_y, btn_w, btn_h};
    l.modal_confirm_btn = Rect{l.modal_box.x + l.modal_box.w / 2 + gap / 2, btn_y, btn_w, btn_h};
    l.modal_close_btn = Rect{l.modal_box.x + (l.modal_box.w - btn_w) / 2, btn_y, btn_w, btn_h};

    return l;
}

} // namespace kaiupdater
