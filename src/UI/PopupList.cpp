#include "UI/PopupList.h"
#include "UI/Shapes.h"
#include "Renderer/FontAtlas.h"
#include "Renderer/GLRenderer.h"
#include "Theme/UiTheme.h"

void drawPopupList(FontAtlas& font, const PopupListView& view, const std::vector<PopupRow>& rows) {
    UiTheme::ChromeScope chromeScope;
    const auto& ui = UiTheme::instance();
    const int total = static_cast<int>(rows.size()), count = view.visible < 0 ? total : std::min(view.visible, total - view.first);
    const float h = view.height(rows.size()), right = view.x + view.w, mid = view.rowH * 0.5f;
    std::vector<float> v;
    if (view.windowed && view.framed) {
        Shapes::rect(v, view.x, view.y, right + 1.f, view.y + h + 1.f, ui.edge());
        Shapes::roundRect(v, view.x + 1.f, view.y + 1.f, right, view.y + h, 4.f, ui.surface());
    } else if (view.windowed) Shapes::rect(v, view.x, view.y, right + 1.f, view.y + h + 1.f, ui.surface());
    else Shapes::panel(v, view.x, view.y, right, view.y + h, 6.f, ui.surface(), ui.edge());
    for (int row = 0; row < count; ++row) {
        const int i = view.first + row;
        const PopupRow& item = rows[i];
        const float y = view.y + 2.f + row * view.rowH, cy = y + mid;
        if (item.separator) { Shapes::rect(v, view.x + 10.f, std::floor(cy), right - 10.f, std::floor(cy) + 1.f, ui.edge()); continue; }
        if (i == view.hover && item.enabled) Shapes::roundRect(v, view.x + 4.f, y + 1.f, right - 4.f, y + view.rowH - 1.f, 4.f, ui.selected());
        const ThemeColor mark = i == view.hover ? ui.label() : ui.dim();
        if (item.submenu) Shapes::chevron(v, right - 14.f, cy, 3.5f, Shapes::Direction::Right, mark);
        if (item.checked) { Shapes::line(v, {view.x + 9.f, cy}, {view.x + 12.f, cy + 3.f}, 1.6f, ui.accent()); Shapes::line(v, {view.x + 12.f, cy + 3.f}, {view.x + 18.f, cy - 4.f}, 1.6f, ui.accent()); }
    }
    if (count < total) {
        const float track = h - 8.f, thumb = std::max(18.f, track * count / total), top = view.y + 4.f + (track - thumb) * view.first / std::max(1, total - count);
        Shapes::roundRect(v, right - 7.f, top, right - 3.f, top + thumb, 2.f, ui.scrollThumb());
    }
    GLRenderer::drawSolid(v);
    for (int row = 0; row < count; ++row) {
        const int i = view.first + row;
        const PopupRow& item = rows[i];
        if (item.separator) continue;
        const float ty = view.y + 2.f + row * view.rowH + (view.rowH - font.lineHeight()) * 0.5f;
        const float g = !item.enabled ? 0.42f : (i == view.hover || item.checked ? 0.96f : 0.82f);
        float hintW = item.hint.empty() ? 0.f : font.measureText(item.hint);
        float labelRight = right - (item.submenu ? 24.f : 12.f) - (hintW > 0.f ? hintW + 12.f : 0.f);
        font.drawTextClipped(item.label, view.x + view.textX, ty, view.x + 4.f, labelRight, g, g, g, 1.f);
        if (hintW > 0.f) font.drawText(item.hint, right - 14.f - hintW, ty, 0.55f, 0.57f, 0.60f, 1.f);
    }
}
