#include "kaiupdater/ui_layout.hpp"

#include <algorithm>

#include "kaiupdater/platform_services.hpp"

namespace kaiupdater {

int scale_px(int px, std::uint32_t viewport_height) {
    return std::max(1, static_cast<int>((static_cast<long long>(px) * viewport_height) / 1080LL));
}

Rect UiLayout::filter_rect(std::size_t index) const {
    const auto count = static_cast<int>(InventoryFilter::Count);
    const auto i = static_cast<int>(index);
    const int left = section_header.w * i / count;
    return {section_header.x + left, section_header.y,
            section_header.w * (i + 1) / count - left, section_header.h};
}

Rect UiLayout::source_menu_item_rect(std::size_t index) const {
    const int top = modal_box.h / 5;
    const int row = (modal_close_btn.y - modal_box.y - top) / static_cast<int>(menu_capacity);
    return {modal_box.x + row / 2, modal_box.y + top + row * static_cast<int>(index),
            modal_box.w - row, row};
}

UiLayout compute_ui_layout(std::uint32_t width, std::uint32_t height) {
    UiLayout l;
    const int w = static_cast<int>(width > 0 ? width : 1920u);
    const int h = static_cast<int>(height > 0 ? height : 1080u);
    const auto sc = [h](int v) { return scale_px(v, static_cast<std::uint32_t>(h)); };

    l.header = {0, 0, w, sc(132)};
    const int footer_h = sc(108);
    l.footer = {0, h - footer_h, w, footer_h};

    const int body_y = l.header.h;
    const int sidebar_w = std::max(sc(420), (w * 32) / 100);
    l.sidebar = {0, body_y, sidebar_w, l.footer.y - body_y};

    const int side_x = sc(80);
    const int side_w = std::max(sc(200), sidebar_w - side_x - sc(40));
    l.sidebar_tab = {side_x, body_y + sc(36), side_w, sc(84)};
    const int banner_y = l.sidebar_tab.y + l.sidebar_tab.h + sc(400);
    l.banner = {side_x, banner_y, side_w, std::max(sc(60), l.footer.y - sc(30) - banner_y)};

    const int content_x = sidebar_w + sc(60);
    const int content_w = std::max(sc(320), w - sc(96) - content_x);
    l.section_header = {content_x, body_y + sc(28), content_w, sc(48)};

    const int list_y = body_y + sc(84);
    const int list_h = std::max(sc(110), l.footer.y - sc(24) - list_y);
    l.row_height = sc(110);
    l.list_area = {content_x, list_y, content_w, list_h};
    l.scrollbar_track = {content_x + content_w + sc(36), list_y, sc(6), list_h};
    l.visible_rows = static_cast<std::size_t>(std::max(1, list_h / l.row_height));

    const int dlg_w = std::min(w - 2 * sc(96), sc(1120));
    const int dlg_h = sc(480);
    const int btn_h = sc(108);
    l.modal_box = {(w - dlg_w) / 2, (h - dlg_h) / 2, dlg_w, dlg_h};
    const int btn_y = l.modal_box.y + dlg_h - btn_h;
    l.modal_cancel_btn = {l.modal_box.x, btn_y, dlg_w / 2, btn_h};
    l.modal_confirm_btn = {l.modal_box.x + dlg_w / 2, btn_y, dlg_w - dlg_w / 2, btn_h};
    l.modal_close_btn = {l.modal_box.x, btn_y, dlg_w, btn_h};

    const int notes_h = std::min(h - 2 * sc(80), sc(760));
    l.notes_box = {l.modal_box.x, (h - notes_h) / 2, dlg_w, notes_h};
    l.notes_close_btn = {l.notes_box.x, l.notes_box.y + notes_h - btn_h, dlg_w, btn_h};

    return l;
}

} // namespace kaiupdater
