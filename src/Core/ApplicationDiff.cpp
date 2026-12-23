// Modification tracking: a line diff between the buffer and the file on disk drives the gutter
// markers, Next/Previous Modification and Revert Hunk.
#include "Core/Application.h"
#include "Core/GitStatus.h"
#include "Settings/SettingsManager.h"
#include "Syntax/SyntaxHighlighter.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

namespace {

std::vector<std::string> splitLines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (true) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) { lines.push_back(text.substr(start)); break; }
        size_t end = nl;
        if (end > start && text[end - 1] == '\r') --end;
        lines.push_back(text.substr(start, end - start));
        start = nl + 1;
    }
    return lines;
}

}  // namespace

// Fills `out` with hunks describing how to turn `oldLines` into `newLines`.
static void diffLines(const std::vector<std::string>& oldLines, const std::vector<std::string>& newLines, std::vector<DiffHunk>& out) {
    size_t prefix = 0;
    while (prefix < oldLines.size() && prefix < newLines.size() && oldLines[prefix] == newLines[prefix]) ++prefix;
    size_t suffix = 0;
    while (suffix < oldLines.size() - prefix && suffix < newLines.size() - prefix &&
           oldLines[oldLines.size() - 1 - suffix] == newLines[newLines.size() - 1 - suffix]) ++suffix;
    size_t oldLen = oldLines.size() - prefix - suffix, newLen = newLines.size() - prefix - suffix;
    if (oldLen == 0 && newLen == 0) return;
    // A single hunk when the middle is too large for an exact LCS.
    if (oldLen * newLen > 4000000) { out.push_back({prefix, prefix + newLen, prefix, prefix + oldLen}); return; }
    std::vector<std::vector<unsigned>> lcs(oldLen + 1, std::vector<unsigned>(newLen + 1, 0));
    for (size_t i = oldLen; i-- > 0;)
        for (size_t j = newLen; j-- > 0;)
            lcs[i][j] = oldLines[prefix + i] == newLines[prefix + j] ? lcs[i + 1][j + 1] + 1 : std::max(lcs[i + 1][j], lcs[i][j + 1]);
    size_t i = 0, j = 0;
    bool open = false;
    DiffHunk cur{};
    auto close = [&] {
        if (open) { out.push_back(cur); open = false; }
    };
    while (i < oldLen || j < newLen) {
        if (i < oldLen && j < newLen && oldLines[prefix + i] == newLines[prefix + j]) { close(); ++i; ++j; continue; }
        if (!open) { cur = {prefix + j, prefix + j, prefix + i, prefix + i}; open = true; }
        if (j < newLen && (i == oldLen || lcs[i][j + 1] >= lcs[i + 1][j])) { ++j; cur.newEnd = prefix + j; }
        else { ++i; cur.oldEnd = prefix + i; }
    }
    close();
}

static std::string readBytes(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

void Application::requestDiffBase() {
    if (diffBaseBusy_.exchange(true)) return;
    diffBaseStale_ = false;
    const bool head = SettingsManager::instance().get<std::string>("git_diff_target", "index") == "head";
    std::thread([this, path = openFilePath_, head] {
        static std::atomic<uint32_t> versions{0};
        auto base = std::make_shared<DiffBase>();
        base->path = path;
        base->tracked = GitStatus::fileText(path, head, base->text);
        if (!base->tracked) base->text = readBytes(path);
        base->version = ++versions;
        { std::lock_guard<std::mutex> lock(diffBaseMutex_); diffBase_ = std::move(base); }
        diffBaseBusy_ = false;
    }).detach();
}

void Application::refreshDiffHunks(bool force) {
    constexpr size_t limit = 2u * 1024u * 1024u;
    static uint32_t cost = 0;
    auto none = [&] { if (!diffHunks_.empty()) { diffHunks_.clear(); ++diffVersion_; } diffKey_.clear(); };
    if (openFilePath_.empty() || largeFileGuarded_ || binaryView_ || textBuffer.size() > limit) { none(); return; }
    std::shared_ptr<const DiffBase> base;
    auto take = [&] { std::lock_guard<std::mutex> lock(diffBaseMutex_); base = diffBase_ && diffBase_->path == openFilePath_ ? diffBase_ : nullptr; };
    take();
    if (!base || diffBaseStale_) requestDiffBase();
    if (force) for (const uint32_t until = SDL_GetTicks() + 3000; (!base || diffBaseBusy_) && SDL_GetTicks() < until; take()) { if (!diffBaseBusy_) requestDiffBase(); SDL_Delay(2); }
    if (!base || base->text.size() > limit) { none(); return; }
    const std::string key = openFilePath_ + "|" + std::to_string(base->version) + "|" + std::to_string(textVersion_) + "|" + std::to_string(textBuffer.size());
    const uint32_t now = SDL_GetTicks();
    if (key == diffKey_ || (!force && cost > 5 && now - diffComputedAt_ < 350)) return;
    std::string text = base->text, decoded, encodingName;
    if (fileEncodings_.count(openFilePath_) && decodeOnOpen(text, decoded, encodingName)) text = std::move(decoded);
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    if (macLineEndingFiles_.count(openFilePath_)) std::replace(text.begin(), text.end(), '\r', '\n');
    diffHunks_.clear();
    diffOldLines_ = splitLines(text);
    diffLines(diffOldLines_, splitLines(textBuffer), diffHunks_);
    ++diffVersion_;
    diffKey_ = key;
    diffComputedAt_ = now;
    cost = SDL_GetTicks() - now;
}

bool Application::inlineDiffShown(const DiffHunk& hunk) const {
    auto open = inlineDiffOpen_.lower_bound(hunk.oldStart);
    return open != inlineDiffOpen_.end() && *open < std::max(hunk.oldEnd, hunk.oldStart + 1);
}

bool Application::hunkHolds(const DiffHunk& hunk, size_t line) const {
    if (hunk.newEnd > hunk.newStart) return line >= hunk.newStart && line < hunk.newEnd;
    return line == std::min(hunk.newStart, totalLines() - 1);
}

// Shows what the changes at the carets replaced, in place. Away from any change it shows all of them, or hides all.
void Application::toggleInlineDiff(bool preferHide) {
    refreshDiffHunks(true);
    if (diffHunks_.empty()) { inlineDiffOpen_.clear(); pluginStatusText_ = "No changes in this file"; pluginStatusUntil_ = SDL_GetTicks() + 2500; return; }
    std::vector<const DiffHunk*> here;
    for (const DiffHunk& hunk : diffHunks_)
        for (const SelRange& s : selections_) {
            bool inside = false;
            for (size_t line = lineOfPos(s.min()), last = lineOfPos(s.max()); line <= last && !inside; ++line) inside = hunkHolds(hunk, line);
            if (inside) { here.push_back(&hunk); break; }
        }
    if (here.empty()) {
        if (!inlineDiffOpen_.empty()) inlineDiffOpen_.clear();
        else if (!preferHide) for (const DiffHunk& hunk : diffHunks_) inlineDiffOpen_.insert(hunk.oldStart);
        return;
    }
    const bool hide = std::any_of(here.begin(), here.end(), [&](const DiffHunk* hunk) { return inlineDiffShown(*hunk); });
    for (const DiffHunk* hunk : here) {
        if (hide) inlineDiffOpen_.erase(inlineDiffOpen_.lower_bound(hunk->oldStart), inlineDiffOpen_.lower_bound(std::max(hunk->oldEnd, hunk->oldStart + 1)));
        else inlineDiffOpen_.insert(hunk->oldStart);
    }
}

void Application::drawModificationMarkers(float gutterRight, float textOriginY, float lineStep, float top, float bottom) {
    if (diffHunks_.empty()) return;
    std::vector<float>& v = solidVerts_;
    auto rect = [&](float x0, float y0, float x1, float y1, float r, float g, float b) {
        y0 = std::max(y0, top); y1 = std::min(y1, bottom);
        if (y1 <= y0) return;
        v.insert(v.end(), {x0,y0,0,0,r,g,b,1, x0,y1,0,0,r,g,b,1, x1,y1,0,0,r,g,b,1, x0,y0,0,0,r,g,b,1, x1,y1,0,0,r,g,b,1, x1,y0,0,0,r,g,b,1});
    };
    auto rowTop = [&](size_t row) { return textOriginY + static_cast<float>(row) * lineStep - scrollY_; };
    for (const DiffHunk& h : diffHunks_) {
        const size_t first = rowOfLine(h.newStart);
        if (h.newEnd == h.newStart) {  // lines were removed here
            const float y0 = rowTop(first);
            if (y0 > top - 6.f && y0 < bottom) rect(gutterRight - 5.f, y0 - 1.f, gutterRight, y0 + 2.f, 0.90f, 0.30f, 0.30f);
            continue;
        }
        const float y0 = rowTop(first), y1 = rowTop(rowOfPos(lineEnd(lineStartForLine(h.newEnd - 1))) + 1);
        if (y1 < top || y0 > bottom) continue;
        const bool added = h.oldStart == h.oldEnd;
        if (added) rect(gutterRight - 3.f, y0, gutterRight, y1, 0.35f, 0.75f, 0.40f);
        else rect(gutterRight - 3.f, y0, gutterRight, y1, 0.95f, 0.70f, 0.25f);
    }
}

void Application::nextModification() {
    refreshDiffHunks(true);
    if (diffHunks_.empty() || selections_.empty()) return;
    size_t line = lineOfPos(selections_[0].cursor);
    for (const DiffHunk& h : diffHunks_) {
        if (h.newStart > line) { selections_.clear(); selections_.emplace_back(lineStartForLine(h.newStart)); ensureCursorVisible(); return; }
    }
    selections_.clear(); selections_.emplace_back(lineStartForLine(diffHunks_.front().newStart)); ensureCursorVisible();
}

void Application::previousModification() {
    refreshDiffHunks(true);
    if (diffHunks_.empty() || selections_.empty()) return;
    size_t line = lineOfPos(selections_[0].cursor);
    for (size_t i = diffHunks_.size(); i-- > 0;) {
        if (diffHunks_[i].newStart < line) { selections_.clear(); selections_.emplace_back(lineStartForLine(diffHunks_[i].newStart)); ensureCursorVisible(); return; }
    }
    selections_.clear(); selections_.emplace_back(lineStartForLine(diffHunks_.back().newStart)); ensureCursorVisible();
}

void Application::revertHunk() {
    if (largeFileGuarded_ || binaryView_ || selections_.empty()) return;
    refreshDiffHunks(true);
    size_t line = lineOfPos(selections_[0].cursor);
    for (const DiffHunk& h : diffHunks_) {
        if (!hunkHolds(h, line)) continue;
        std::vector<std::string> now = splitLines(textBuffer);
        std::vector<std::string> result(now.begin(), now.begin() + static_cast<std::ptrdiff_t>(h.newStart));
        result.insert(result.end(), diffOldLines_.begin() + static_cast<std::ptrdiff_t>(h.oldStart), diffOldLines_.begin() + static_cast<std::ptrdiff_t>(h.oldEnd));
        result.insert(result.end(), now.begin() + static_cast<std::ptrdiff_t>(h.newEnd), now.end());
        bool crlf = textBuffer.find("\r\n") != std::string::npos;
        std::string joined;
        for (size_t i = 0; i < result.size(); ++i) { if (i) joined += crlf ? "\r\n" : "\n"; joined += result[i]; }
        pushUndo();
        textBuffer = joined;
        selections_.clear(); selections_.emplace_back(std::min(textBuffer.size(), lineStartForLine(h.newStart)));
        invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
        return;
    }
}

void Application::revertAllModifications() {
    if (largeFileGuarded_ || binaryView_ || openFilePath_.empty()) return;
    refreshDiffHunks(true);
    if (diffHunks_.empty()) return;
    const bool crlf = textBuffer.find("\r\n") != std::string::npos;
    std::string joined;
    for (size_t i = 0; i < diffOldLines_.size(); ++i) { if (i) joined += crlf ? "\r\n" : "\n"; joined += diffOldLines_[i]; }
    pushUndo();
    textBuffer = std::move(joined);
    for (SelRange& s : selections_) { s.anchor = std::min(s.anchor, textBuffer.size()); s.cursor = std::min(s.cursor, textBuffer.size()); }
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
}

void Application::cloneTab(size_t index) {
    saveCurrentTab();
    if (index >= tabs_.size() || tabs_[index].largeFileGuarded) return;
    TabBuffer copy = tabs_[index];
    copy.preview = false;
    tabs_.insert(tabs_.begin() + static_cast<std::ptrdiff_t>(index) + 1, std::move(copy));
    for (auto& group : editorGroups_) if (group.tab > index) ++group.tab;
    if (activeTab_ > index) ++activeTab_;
    addEditorGroupForTab(index + 1);
}

// Opens the difference between two texts as a unified diff with three lines of context.
void Application::showDiff(const std::string& oldName, const std::string& oldText, const std::string& newName, const std::string& newText) {
    constexpr size_t context = 3;
    const std::vector<std::string> a = splitLines(oldText), b = splitLines(newText);
    std::vector<DiffHunk> hunks;
    diffLines(a, b, hunks);
    if (hunks.empty()) { pluginStatusText_ = "No differences"; pluginStatusUntil_ = SDL_GetTicks() + 2500; return; }
    std::ostringstream out;
    out << "--- " << oldName << "\n+++ " << newName << "\n";
    for (size_t first = 0; first < hunks.size();) {
        size_t last = first;
        while (last + 1 < hunks.size() && hunks[last + 1].oldStart - hunks[last].oldEnd <= context * 2) ++last;
        const size_t lead = std::min(context, hunks[first].oldStart), oldFrom = hunks[first].oldStart - lead, newFrom = hunks[first].newStart - lead;
        const size_t oldTo = std::min(a.size(), hunks[last].oldEnd + context), newTo = std::min(b.size(), hunks[last].newEnd + context);
        out << "@@ -" << oldFrom + 1 << "," << oldTo - oldFrom << " +" << newFrom + 1 << "," << newTo - newFrom << " @@\n";
        size_t at = oldFrom;
        for (; first <= last; ++first) {
            for (; at < hunks[first].oldStart; ++at) out << " " << a[at] << "\n";
            for (; at < hunks[first].oldEnd; ++at) out << "-" << a[at] << "\n";
            for (size_t i = hunks[first].newStart; i < hunks[first].newEnd; ++i) out << "+" << b[i] << "\n";
        }
        for (; at < oldTo; ++at) out << " " << a[at] << "\n";
    }
    newBuffer();
    textBuffer = out.str();
    invalidateLineIndex(); maxLineWidthDirty_ = true; indentsDirty_ = true;
    openFile_ = "Diff";
    if (activeTab_ < tabs_.size()) tabs_[activeTab_].fileName = "Diff";
    dirty_ = false;
    selections_.clear(); selections_.emplace_back(0);
    setSyntaxByName("Diff");
}

void Application::diffWithTab(size_t otherIndex) {
    saveCurrentTab();
    if (otherIndex >= tabs_.size() || activeTab_ >= tabs_.size() || otherIndex == activeTab_) return;
    const TabBuffer other = tabs_[otherIndex], current = tabs_[activeTab_];
    showDiff(other.fileName.empty() ? "untitled" : other.fileName, other.text, current.fileName.empty() ? "untitled" : current.fileName, current.text);
}

void Application::diffWithSaved() {
    if (openFilePath_.empty() || binaryView_ || largeFileGuarded_) return;
    std::string saved = readBytes(openFilePath_), decoded, encodingName;
    if (decodeOnOpen(saved, decoded, encodingName)) saved = std::move(decoded);
    showDiff(openFile_ + " (saved)", saved, openFile_, std::string(textBuffer));
}
