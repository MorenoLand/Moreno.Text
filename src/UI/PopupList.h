#pragma once
// The list surface behind every menu, context menu and dropdown.
#include <string>
#include <vector>

struct PopupRow {
    std::string label, hint;
    bool separator = false, enabled = true, checked = false, submenu = false;
};

struct PopupListView {
    float x = 0.f, y = 0.f, w = 0.f, rowH = 24.f, textX = 12.f;
    int hover = -1, first = 0, visible = -1;
    bool windowed = false;   // fills a native popup window, which supplies its own corners and shadow
    bool framed = false;     // shares that window with other panels, so it draws its own outline
    float height(size_t rows) const { return 4.f + rowH * static_cast<float>(visible < 0 ? rows : static_cast<size_t>(visible)); }
};

void drawPopupList(class FontAtlas& font, const PopupListView& view, const std::vector<PopupRow>& rows);
