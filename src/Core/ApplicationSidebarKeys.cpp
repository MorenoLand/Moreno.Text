// The open files list at the top of the side bar, and moving through the side bar with the keyboard.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "Settings/SettingsManager.h"
#include "Theme/UiTheme.h"
#include "UI/Shapes.h"
#include "UI/StatusBar.h"
#include "UI/Titlebar.h"
#include <algorithm>
#include <functional>

#ifdef None
#undef None
#endif

namespace {
constexpr float kRowH = 22.f, kLabelH = 26.f, kFilesGap = 6.f;
}

float Application::sidebarFilesH() const { return openFilesShown_ && !tabs_.empty() ? kLabelH + kRowH * static_cast<float>(tabs_.size()) + kFilesGap : 0.f; }

// Everything listed in the side bar, top to bottom.
std::vector<Application::SidebarRow> Application::sidebarRows() {
    std::vector<SidebarRow> rows;
    if (openFilesShown_) for (size_t i = 0; i < tabs_.size(); ++i) rows.push_back({static_cast<int>(i), nullptr, nullptr, kLabelH + kRowH * static_cast<float>(i)});
    float y = sidebarFilesH() + kLabelH;
    std::function<void(SidebarNode&, SidebarNode*, bool)> add = [&](SidebarNode& node, SidebarNode* parent, bool root) {
        if (!root || !node.name.empty()) { rows.push_back({-1, &node, parent, y}); y += kRowH; }
        if (node.folder && node.expanded) for (auto& child : node.children) add(child, &node, false);
    };
    for (SidebarNode* root : sidebarRoots()) add(*root, nullptr, true);
    return rows;
}

void Application::focusSidebar() {
    sidebarVisible_ = true;
    sidebarFocus_ = true;
    const std::vector<SidebarRow> rows = sidebarRows();
    sidebarCursor_ = 0;
    for (size_t i = 0; i < rows.size(); ++i) if (rows[i].tab == static_cast<int>(activeTab_) || (rows[i].node && !rows[i].node->folder && rows[i].node->path == openFilePath_)) { sidebarCursor_ = i; break; }
}

void Application::toggleOpenFiles() {
    openFilesShown_ = !openFilesShown_;
    SettingsManager::instance().set("side_bar_open_files", openFilesShown_);
    SettingsManager::instance().save();
}

bool Application::handleSidebarKey(const SDL_Event& e) {
    if (!sidebarFocus_) return false;
    if (!sidebarVisible_) { sidebarFocus_ = false; return false; }
    if (e.type == SDL_TEXTINPUT) return true;
    if (e.type != SDL_KEYDOWN) return false;
    const auto sym = e.key.keysym.sym;
    if (sym == SDLK_ESCAPE) { sidebarFocus_ = false; return true; }
    if (e.key.keysym.mod & (KMOD_CTRL | KMOD_ALT)) return false;
    std::vector<SidebarRow> rows = sidebarRows();
    if (rows.empty()) { sidebarFocus_ = false; return false; }
    sidebarCursor_ = std::min(sidebarCursor_, rows.size() - 1);
    const SidebarRow row = rows[sidebarCursor_];
    const bool open = row.node && row.node->folder && row.node->expanded;
    auto toggle = [&] { row.node->expanded = !row.node->expanded; if (row.node->expanded && row.node->children.empty()) buildSidebarNode(*row.node); };
    if (sym == SDLK_UP) { if (sidebarCursor_ > 0) --sidebarCursor_; }
    else if (sym == SDLK_DOWN) sidebarCursor_ = std::min(sidebarCursor_ + 1, rows.size() - 1);
    else if (sym == SDLK_HOME) sidebarCursor_ = 0;
    else if (sym == SDLK_END) sidebarCursor_ = rows.size() - 1;
    else if (sym == SDLK_RIGHT) { if (row.node && row.node->folder && !open) toggle(); else if (open && sidebarCursor_ + 1 < rows.size()) ++sidebarCursor_; }
    else if (sym == SDLK_LEFT) {
        if (open) toggle();
        else if (row.parent) for (size_t i = 0; i < rows.size(); ++i) if (rows[i].node == row.parent) { sidebarCursor_ = i; break; }
    } else if (sym == SDLK_RETURN || sym == SDLK_KP_ENTER || sym == SDLK_SPACE) {
        if (row.node && row.node->folder) toggle();
        else {
            if (row.tab >= 0) switchToTab(static_cast<size_t>(row.tab)); else openFile(std::string(row.node->path), sym == SDLK_SPACE);
            sidebarFocus_ = sym == SDLK_SPACE;
        }
    } else if (sym == SDLK_DELETE && row.tab >= 0) closeTab(static_cast<size_t>(row.tab));
    else return true;
    rows = sidebarRows();
    if (rows.empty()) return true;
    sidebarCursor_ = std::min(sidebarCursor_, rows.size() - 1);
    int windowH = 0;
    SDL_GetWindowSize(window_, nullptr, &windowH);
    const float viewH = static_cast<float>(windowH) - statusbar_->height() - titlebar_->height() - tabBarH_, y = rows[sidebarCursor_].y;
    if (y - kLabelH < sidebarScrollY_) sidebarScrollY_ = y - kLabelH; else if (y + kRowH * 2.f > sidebarScrollY_ + viewH) sidebarScrollY_ = y + kRowH * 2.f - viewH;
    return true;
}

// Clicks on the open files list. False when the pointer is not on it.
bool Application::clickOpenFile(const SDL_Event& e, float top) {
    if (!openFilesShown_ || e.type != SDL_MOUSEBUTTONDOWN || static_cast<float>(e.button.x) > sidebarWidth_ - 8.f) return false;
    const float y = static_cast<float>(e.button.y) - top + sidebarScrollY_ - kLabelH + 3.f;
    if (y < 0.f || y >= kRowH * static_cast<float>(tabs_.size())) return false;
    const size_t index = static_cast<size_t>(y / kRowH);
    if (e.button.button == 3) { tabContextOpen_ = true; tabContextIndex_ = index; tabContextX_ = static_cast<float>(e.button.x); tabContextY_ = static_cast<float>(e.button.y); tabContextHover_ = -1; }
    else if (e.button.button == 2 || e.button.x < 24) closeTab(index);
    else { if (e.button.clicks >= 2) tabs_[index].preview = false; switchToTab(index); }
    return true;
}

void Application::drawOpenFiles(FontAtlas& font, std::vector<float>& v, const std::function<void(const std::string&, float, float, float, const ThemeColor&)>& text, float top, float bottom, float scale) {
    const auto& ui = UiTheme::instance();
    if (openFilesShown_ && !tabs_.empty()) {
        text("OPEN FILES", 12.f, top + 5.f - sidebarScrollY_, scale * 0.86f, {0.55f, 0.57f, 0.60f, 1.f});
        for (size_t i = 0; i < tabs_.size(); ++i) {
            const float y = top + kLabelH + kRowH * static_cast<float>(i) - sidebarScrollY_, cy = y + 8.f;
            if (y + kRowH < top || y > bottom) continue;
            const bool active = i == activeTab_, dirty = active ? dirty_ : tabs_[i].dirty;
            const bool hover = !sidebarResizing_ && mouseX_ >= 0 && mouseX_ < sidebarWidth_ - 8.f && mouseY_ >= y - 3.f && mouseY_ < y + kRowH - 3.f;
            if (active || hover) Shapes::roundRect(v, 4.f, y - 2.f, sidebarWidth_ - 5.f, y + kRowH - 4.f, 4.f, ui.selected(), active ? 0.9f : 0.45f);
            const ThemeColor mark = hover && mouseX_ < 24 ? ui.label() : ui.dim();
            if (dirty && !(hover && mouseX_ < 24)) Shapes::circle(v, 15.f, cy, 3.4f, ui.dim());
            else if (hover || active) { Shapes::line(v, {11.8f, cy - 3.2f}, {18.2f, cy + 3.2f}, 1.4f, mark); Shapes::line(v, {18.2f, cy - 3.2f}, {11.8f, cy + 3.2f}, 1.4f, mark); }
            text(tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName, 28.f, y + 8.f - font.lineHeight() * scale * 0.5f, scale, active ? ThemeColor{0.94f, 0.94f, 0.97f, 1.f} : ThemeColor{0.73f, 0.73f, 0.76f, 1.f});
        }
    }
    if (!sidebarFocus_) return;
    const std::vector<SidebarRow> rows = sidebarRows();
    if (rows.empty()) return;
    const float y = top + rows[std::min(sidebarCursor_, rows.size() - 1)].y - sidebarScrollY_;
    Shapes::roundRect(v, 4.f, y - 2.f, sidebarWidth_ - 5.f, y + kRowH - 4.f, 4.f, ui.accent(), 0.38f);
}

// Without the menu bar the logo button still opens every menu.
void Application::toggleMenuBar() {
    const bool visible = !SettingsManager::instance().get<bool>("menu_visible", true);
    SettingsManager::instance().set("menu_visible", visible);
    SettingsManager::instance().save();
    titlebar_->setMenuVisible(visible);
}
