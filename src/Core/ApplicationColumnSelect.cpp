// Middle-button drag selects a rectangular block, one selection per line. A middle click without a drag still starts
// auto-scroll as before.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "UI/Titlebar.h"
#include "UI/Gutter.h"
#include "UI/StatusBar.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cmath>

#ifdef None
#undef None
#endif

bool Application::handleMiddleColumnSelect(const SDL_Event& e) {
    if (binaryView_ || largeFileGuarded_ || editorGroups_.size() > 1) return false;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    float tbH = titlebar_->height() + tabBarH_;
    float textX = (sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width() + 8.f;
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 2) {
        if (autoScrollActive_) { autoScrollActive_ = false; return true; }
        float x = static_cast<float>(e.button.x), y = static_cast<float>(e.button.y);
        if (x < textX - 8.f || y < tbH || y >= static_cast<float>(wh) - statusbar_->height()) return false;
        columnDragging_ = true;
        columnMoved_ = false;
        columnStartX_ = x; columnStartY_ = y;
        columnStartRow_ = rowAtY(y);
        return true;
    }
    if (!columnDragging_) return false;
    if (e.type == SDL_MOUSEMOTION && (e.motion.state & SDL_BUTTON_MMASK)) {
        float x = static_cast<float>(e.motion.x), y = static_cast<float>(e.motion.y);
        if (!columnMoved_ && std::abs(x - columnStartX_) + std::abs(y - columnStartY_) < 4.f) return true;
        columnMoved_ = true;
        size_t a = columnStartRow_, b = rowAtY(y);
        if (a > b) std::swap(a, b);
        float x0 = columnStartX_ - textX + scrollX_, x1 = x - textX + scrollX_;
        std::vector<SelRange> block;
        for (size_t index = a; index <= b; ++index) {
            const TextRow row = rowAt(index);
            if (row.removed < 0) block.emplace_back(posInRow(row, x0), posInRow(row, x1));
        }
        if (!block.empty()) selections_ = std::move(block);
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 2) {
        columnDragging_ = false;
        if (!columnMoved_) {  // a plain middle click: auto-scroll, like before
            autoScrollActive_ = true;
            autoScrollAnchorX_ = columnStartX_;
            autoScrollAnchorY_ = columnStartY_;
            autoScrollLastTick_ = SDL_GetTicks();
        }
        return true;
    }
    return false;
}

// Maps a window pixel to a text offset for the active single pane. zone: 1 text, 2 gutter, 0 not over the editor.
size_t Application::textOffsetAt(float x, float y, int& zone) {
    zone = 0;
    if (binaryView_ || largeFileGuarded_ || editorGroups_.size() > 1 || selections_.empty()) return 0;
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    float tbH = titlebar_->height() + tabBarH_;
    float left = sidebarVisible_ ? sidebarWidth_ : 0.f;
    float textX = left + gutter_->width() + 8.f;
    if (y < tbH || y >= static_cast<float>(wh) - statusbar_->height() || x < left || x >= static_cast<float>(ww)) return 0;
    const TextRow row = rowAt(rowAtY(y));
    zone = x < textX - 8.f ? 2 : 1;
    return zone == 2 ? row.start : posInRow(row, x - textX + scrollX_);
}
