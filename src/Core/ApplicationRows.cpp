// Screen rows. Word wrap, folds and inline diffs all change which row a line is on, so everything that turns a text
// position into a place on screen, or a click into a text position, goes through here.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "UI/Gutter.h"
#include "UI/Minimap.h"
#include "UI/StatusBar.h"
#include "UI/Titlebar.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cmath>

#ifdef None
#undef None
#endif

namespace {

struct GlyphStep { size_t next; float advance; bool space; };

GlyphStep glyphStep(std::string_view text, size_t at) {
    const unsigned char c = static_cast<unsigned char>(text[at]);
    if (c == '\t') return {at + 1, fontAtlas().measureText("\t"), true};
    size_t next = at + 1;
    while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80) ++next;
    return {next, c < 0x80 ? static_cast<float>(fontAtlas().getGlyph(c).advance) : fontAtlas().measureText(text.substr(at, next - at)), c == ' '};
}

}  // namespace

// Offsets where `line` continues on another row, breaking after spaces when it can. Continued rows keep the line's indent.
std::vector<size_t> Application::wrapBreaks(std::string_view line, float width, float& indent) {
    std::vector<size_t> breaks;
    indent = 0.f;
    const float space = static_cast<float>(fontAtlas().getGlyph(' ').advance);
    if (width <= 0.f || (line.size() * space <= width && line.find('\t') == std::string_view::npos)) return breaks;
    const size_t text = std::min(line.find_first_not_of(" \t"), line.size());
    indent = fontAtlas().measureText(line.substr(0, text));
    if (indent > width * 0.5f) indent = 0.f;
    size_t start = 0, candidate = 0;
    float x = 0.f, candidateX = 0.f;
    for (size_t at = 0; at < line.size();) {
        const GlyphStep glyph = glyphStep(line, at);
        while (!glyph.space && at > start && x + glyph.advance > width) {
            const bool word = candidate > start && candidate > text;
            start = word ? candidate : at;
            x = indent + (word ? x - candidateX : 0.f);
            breaks.push_back(start);
            candidate = start;
        }
        x += glyph.advance;
        at = glyph.next;
        if (glyph.space) { candidate = at; candidateX = x; }
    }
    return breaks;
}

Application::EditorArea Application::editorArea() {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    const float w = static_cast<float>(ww), areaBottom = static_cast<float>(wh) - statusbar_->height(), sideW = sidebarVisible_ ? sidebarWidth_ : 0.f;
    const size_t groups = std::max<size_t>(1, editorGroups_.size());
    const PaneRect pane = paneRectFor(std::min(activeGroup_, groups - 1), groups, sideW, w, titlebar_->height() + tabBarH_, areaBottom);
    size_t columns = 1, rows = 1;
    layoutGrid(groups, columns, rows);
    const float groupW = std::max(1.f, w - sideW) / static_cast<float>(std::max<size_t>(1, columns));
    EditorArea area;
    area.left = pane.l;
    area.paneRight = pane.r;
    area.top = pane.t;
    area.right = pane.r - (minimapVisible_ && groupW > 260.f ? std::min(minimap_->width(), std::max(0.f, groupW * 0.18f)) : 10.f);
    area.bottom = pane.b - (pane.b >= areaBottom - 0.5f ? findBarHeight() : 0.f);
    area.textX = pane.l + gutter_->width() + 8.f;
    area.originY = pane.t + fontAtlas().ascent() + 5.f;
    computeMaxLineWidth();
    if (!wordWrap_ && maxLineWidth_ > area.right - area.textX && area.right > area.textX) area.bottom -= 12.f;
    return area;
}

// Distraction-free mode sets the text in a column in the middle of the window, `wrap_width` characters wide (80 when unset).
float Application::centeredColumn() {
    if (!distractionFree_ || editorGroups_.size() > 1 || binaryView_ || imageFor(openFilePath_, binaryView_)) return 0.f;
    return static_cast<float>(wrapColumn_ > 0 ? wrapColumn_ : 80) * static_cast<float>(fontAtlas().getGlyph(' ').advance) + 0.5f;
}

void Application::placeTextColumn() {
    const float column = centeredColumn();
    if (column <= 0.f) { gutter_->setHidden(false, 0.f); return; }
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    const float room = static_cast<float>(ww) - (sidebarVisible_ ? sidebarWidth_ : 0.f) - (minimapVisible_ ? minimap_->width() : 0.f);
    gutter_->setHidden(true, std::max(8.f, std::floor((room - column) * 0.5f) - 8.f));
}

float Application::wrapWidth() {
    if (!wordWrap_ || binaryView_ || largeFileGuarded_) return 0.f;
    const EditorArea area = editorArea();
    const float space = static_cast<float>(fontAtlas().getGlyph(' ').advance);
    float width = area.right - area.textX - 6.f;
    if (wrapColumn_ > 0) width = std::min(width, wrapColumn_ * space + 0.5f);
    if (const float column = centeredColumn(); column > 0.f) width = std::min(width, column);
    return std::max(width, 10.f * space);
}

// Folds and bookmarks are kept as line numbers; an edit above them moves them along with their text.
void Application::trackLineMarks() {
    if ((foldedRegions_.empty() && bookmarks_.empty()) || largeFileGuarded_) { marksTab_ = std::string::npos; marksText_.clear(); return; }
    const bool sameTab = marksTab_ == activeTab_;
    if (sameTab && marksVersion_ == textVersion_ && marksText_.size() == textBuffer.size()) return;
    if (sameTab) {
        const std::string& was = marksText_;
        const size_t shorter = std::min(was.size(), textBuffer.size());
        const size_t head = static_cast<size_t>(std::mismatch(was.begin(), was.begin() + static_cast<std::ptrdiff_t>(shorter), textBuffer.begin()).first - was.begin());
        size_t tail = 0;
        while (tail < shorter - head && was[was.size() - 1 - tail] == textBuffer[textBuffer.size() - 1 - tail]) ++tail;
        const size_t editEnd = was.size() - tail;
        std::vector<size_t> starts{0};
        for (size_t nl = was.find('\n'); nl != std::string::npos; nl = was.find('\n', nl + 1)) starts.push_back(nl + 1);
        auto moved = [&](int line, bool& cut) {
            const size_t pos = line >= 0 && static_cast<size_t>(line) < starts.size() ? starts[static_cast<size_t>(line)] : was.size();
            cut = pos > head && pos < editEnd;
            return static_cast<int>(lineOfPos(pos >= editEnd ? pos + textBuffer.size() - was.size() : std::min(pos, head)));
        };
        std::set<std::pair<int, int>> folds;
        std::set<int> bookmarks;
        for (const auto& [first, last] : foldedRegions_) {
            bool cut = false, endCut = false;
            const int a = moved(first, cut), b = moved(last, endCut);
            if (!cut && b > a) folds.insert({a, b});
        }
        for (int line : bookmarks_) { bool cut = false; bookmarks.insert(moved(line, cut)); }
        foldedRegions_ = std::move(folds);
        bookmarks_ = std::move(bookmarks);
    }
    marksText_ = textBuffer;
    marksTab_ = activeTab_;
    marksVersion_ = textVersion_;
}

// Rebuilds the row list when the text, the wrap width, a fold or an inline diff changed. Without any of those a row is a line.
void Application::syncRows() {
    trackLineMarks();
    placeTextColumn();
    const bool plain = binaryView_ || largeFileGuarded_;
    const float width = wrapWidth(), step = fontAtlas().lineHeight();
    RowKey key{activeTab_, textVersion_, textBuffer.size(), width, static_cast<float>(fontAtlas().getGlyph(' ').advance), plain ? decltype(foldedRegions_){} : foldedRegions_,
               plain ? decltype(inlineDiffOpen_){} : inlineDiffOpen_, inlineDiffOpen_.empty() ? 0u : diffVersion_};
    if (key == rowsKey_) return;
    const bool sameText = std::get<0>(key) == std::get<0>(rowsKey_) && std::get<1>(key) == std::get<1>(rowsKey_) && std::get<2>(key) == std::get<2>(rowsKey_);
    const size_t topRow = static_cast<size_t>(std::max(0.f, scrollY_ / step));
    const TextRow top = sameText ? rowAt(topRow) : TextRow{};
    const float topOffset = scrollY_ - static_cast<float>(topRow) * step;
    if (sameText && std::get<5>(key) != std::get<5>(rowsKey_)) {   // something was just folded: carets inside it move to the line that stays
        for (SelRange& s : selections_) for (size_t* pos : {&s.anchor, &s.cursor}) if (isFolded(lineOfPos(*pos))) *pos = skipFold(*pos, false);
    }
    const auto& folds = std::get<5>(key);
    rows_.clear(); rowOfLine_.clear();
    if (width > 0.f || !folds.empty() || !std::get<6>(key).empty()) {
        const size_t lines = totalLines();
        rows_.reserve(lines); rowOfLine_.reserve(lines);
        auto fold = folds.begin();
        auto hunk = diffHunks_.begin();
        int hiddenTo = -1;
        auto addRemoved = [&](size_t line, bool hidden) {
            for (; hunk != diffHunks_.end() && hunk->newStart <= line; ++hunk) {
                if (hidden || !inlineDiffShown(*hunk)) continue;
                for (size_t old = hunk->oldStart; old < hunk->oldEnd; ++old) { TextRow row; row.line = line; row.start = row.end = lineStartForLine(line); row.removed = static_cast<int>(old); rows_.push_back(row); }
            }
        };
        size_t lastTextRow = 0;
        for (size_t line = 0; line < lines; ++line) {
            for (; fold != folds.end() && fold->first < static_cast<int>(line); ++fold) hiddenTo = std::max(hiddenTo, fold->second);
            const bool hidden = static_cast<int>(line) <= hiddenTo;
            addRemoved(line, hidden);
            if (hidden) { rowOfLine_.push_back(lastTextRow); continue; }
            rowOfLine_.push_back(rows_.size());
            TextRow row;
            row.line = line; row.start = lineStartForLine(line);
            const size_t end = line + 1 < lines ? lineStartForLine(line + 1) - 1 : textBuffer.size();
            const size_t lineStop = end > row.start && textBuffer[end - 1] == '\r' ? end - 1 : end;
            float indent = 0.f;
            for (size_t at : wrapBreaks(std::string_view(textBuffer.data() + row.start, lineStop - row.start), width, indent)) {
                TextRow next = row;
                row.end = lineStartForLine(line) + at; row.last = false;
                next.start = row.end; next.first = false; next.indent = indent;
                rows_.push_back(row);
                row = next;
            }
            row.end = lineStop; row.last = true;
            lastTextRow = rows_.size();
            rows_.push_back(row);
        }
        addRemoved(std::string::npos, false);
    }
    rowsKey_ = std::move(key);
    if (sameText) scrollY_ = std::max(0.f, static_cast<float>(rowOfPos(top.start)) * step + topOffset);
}

size_t Application::rowCount() const { return rows_.empty() ? totalLines() : rows_.size(); }

Application::TextRow Application::rowAt(size_t index) const {
    if (!rows_.empty()) return rows_[std::min(index, rows_.size() - 1)];
    TextRow row;
    row.line = std::min(index, totalLines() - 1);
    row.start = lineStartForLine(row.line);
    row.end = lineEnd(row.start);
    return row;
}

size_t Application::rowOfLine(size_t line) const {
    if (rows_.empty()) return line;
    return line < rowOfLine_.size() ? rowOfLine_[line] : rows_.size();
}

size_t Application::rowOfPos(size_t pos) const {
    const size_t line = lineOfPos(pos);
    if (rows_.empty()) return line;
    size_t row = std::min(rowOfLine(line), rows_.size() - 1);
    while (row + 1 < rows_.size() && rows_[row + 1].line == line && rows_[row + 1].removed < 0 && rows_[row + 1].start <= pos) ++row;
    return row;
}

float Application::xInRow(const TextRow& row, size_t pos) const {
    const size_t end = std::min(row.end, textBuffer.size()), start = std::min(row.start, end);
    return row.indent + fontAtlas().measureText(std::string_view(textBuffer.data() + start, std::clamp(pos, start, end) - start));
}

size_t Application::posInRow(const TextRow& row, float x) const {
    const size_t end = std::min(row.end, textBuffer.size()), start = std::min(row.start, end);
    const std::string_view text(textBuffer.data() + start, end - start);
    float pen = row.indent;
    size_t at = 0, previous = 0;
    while (at < text.size()) {
        const GlyphStep glyph = glyphStep(text, at);
        if (x < pen + glyph.advance * 0.5f) return start + at;
        pen += glyph.advance;
        previous = at;
        at = glyph.next;
    }
    return start + (row.last ? at : previous);   // the end of a wrapped row belongs to the next one
}

size_t Application::rowAtY(float y) {
    syncRows();
    const float rel = y - editorArea().originY + scrollY_;
    return std::min(rel > 0.f ? static_cast<size_t>(rel / fontAtlas().lineHeight()) : 0, rowCount() - 1);
}

size_t Application::posAtPoint(float x, float y) {
    const size_t row = rowAtY(y);
    return posInRow(rowAt(row), x - editorArea().textX + scrollX_);
}

// Moves `pos` up or down by rows, keeping to the column at `x`; a negative x takes the column from `pos`.
size_t Application::stepRows(size_t pos, long delta, float& x) {
    syncRows();
    const long from = static_cast<long>(rowOfPos(pos)), count = static_cast<long>(rowCount());
    if (x < 0.f) x = xInRow(rowAt(static_cast<size_t>(from)), pos);
    long to = std::clamp(from + delta, 0L, count - 1);
    const long direction = delta < 0 ? -1 : 1;
    while (to > 0 && to < count - 1 && rowAt(static_cast<size_t>(to)).removed >= 0) to += direction;
    return to == from || rowAt(static_cast<size_t>(to)).removed >= 0 ? pos : posInRow(rowAt(static_cast<size_t>(to)), x);
}

// Where a caret inside folded text goes: past the fold, or to the end of the line that is still shown.
size_t Application::skipFold(size_t pos, bool forward) const {
    const size_t line = lineOfPos(pos);
    size_t shown = line;
    if (forward) {
        while (shown < totalLines() && isFolded(shown)) ++shown;
        if (shown < totalLines()) return lineStartForLine(shown);
        shown = line;
    }
    while (shown > 0 && isFolded(shown)) --shown;
    return lineEnd(lineStartForLine(shown));
}

// The dots drawn after a folded line: left and right edge, from the text origin.
std::pair<float, float> Application::foldPill(const TextRow& row) const {
    const float left = xInRow(row, row.end) + fontAtlas().getGlyph(' ').advance * 0.75f;
    return {left, left + 22.f};
}

float Application::maxScrollY() {
    const EditorArea area = editorArea();
    const float step = fontAtlas().lineHeight();
    return std::max(0.f, static_cast<float>(rowCount()) * step + (scrollPastEnd_ ? step * 5.f : 0.f) - (area.bottom - area.originY));
}

void Application::ensureCursorVisible() {
    if (selections_.empty()) return;
    syncRows();
    const size_t cursor = std::min(selections_[0].cursor, textBuffer.size());
    const int line = static_cast<int>(lineOfPos(cursor));
    bool opened = false;
    for (auto it = foldedRegions_.begin(); it != foldedRegions_.end();) {
        const bool holds = line > it->first && line <= it->second;
        opened = opened || holds;
        it = holds ? foldedRegions_.erase(it) : std::next(it);
    }
    if (opened) syncRows();
    const EditorArea area = editorArea();
    const float step = fontAtlas().lineHeight(), editorW = area.right - area.textX;
    const size_t row = rowOfPos(cursor);
    if (!wordWrap_ && editorW > 0.f) {
        const float x = xInRow(rowAt(row), cursor), pad = 24.f;
        if (x < scrollX_ + pad) scrollX_ = std::max(0.f, x - pad * 3.f);
        else if (x > scrollX_ + editorW - pad) scrollX_ = x - editorW + pad * 3.f;
        scrollX_ = std::clamp(scrollX_, 0.f, std::max(0.f, maxLineWidth_ - editorW));
    }
    const float y = area.originY + static_cast<float>(row) * step - scrollY_;
    const float context = std::min(static_cast<float>(scrollContextLines_) * step, std::max(0.f, (area.bottom - area.originY) / 2.f - step));
    if (y - context < area.originY) scrollY_ -= area.originY - (y - context);
    else if (y + step + context > area.bottom) scrollY_ += y + step + context - area.bottom;
    scrollY_ = std::clamp(scrollY_, 0.f, maxScrollY());
}

void Application::showAtCenter() {
    if (selections_.empty()) return;
    syncRows();
    const EditorArea area = editorArea();
    const float step = fontAtlas().lineHeight();
    scrollY_ = std::clamp(static_cast<float>(rowOfPos(selections_[0].cursor)) * step - (area.bottom - area.top - step) * 0.5f, 0.f, maxScrollY());
}
