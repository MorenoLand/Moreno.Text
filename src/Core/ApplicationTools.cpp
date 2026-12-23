// Commands that rewrite the selected text, and the ones that hand the current file to something outside the editor.
#include "Core/Application.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

namespace {

// Sums such as "2 * (3 + 4) ^ 2". `ok` turns false on anything that is not one.
struct Sum {
    const std::string& text;
    size_t at = 0;
    int depth = 0;
    bool ok = true;
    char peek() { while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at]))) ++at; return at < text.size() ? text[at] : '\0'; }
    double value() {
        const char c = peek();
        if (++depth > 200) { ok = false; return 0; }
        double out = 0;
        if (c == '-' || c == '+') { ++at; out = power(); if (c == '-') out = -out; }
        else if (c == '(') { ++at; out = add(); if (peek() == ')') ++at; else ok = false; }
        else {
            const char* start = text.c_str() + at;
            char* end = nullptr;
            out = std::isdigit(static_cast<unsigned char>(c)) || c == '.' ? std::strtod(start, &end) : 0;
            if (!end || end == start) ok = false; else at += static_cast<size_t>(end - start);
        }
        --depth;
        return out;
    }
    double power() { const double base = value(); if (!ok) return 0; if (peek() == '^') { ++at; return std::pow(base, power()); } return base; }
    double multiply() {
        double out = power();
        for (char c = peek(); ok && (c == '*' || c == '/' || c == '%'); c = peek()) { ++at; const double by = power(); out = c == '*' ? out * by : c == '/' ? out / by : std::fmod(out, by); }
        return out;
    }
    double add() {
        double out = multiply();
        for (char c = peek(); ok && (c == '+' || c == '-'); c = peek()) { ++at; const double by = multiply(); out = c == '+' ? out + by : out - by; }
        return out;
    }
};

}  // namespace

// Replaces ranges of the text in one undo step. They must be in order and not overlap; carets keep their place.
void Application::replaceRanges(const std::vector<std::pair<SelRange, std::string>>& changes) {
    if (changes.empty() || binaryView_ || largeFileGuarded_) return;
    std::string out;
    out.reserve(textBuffer.size());
    size_t from = 0;
    std::vector<std::pair<size_t, long long>> shifts;   // from this offset on, positions move by this much
    long long shift = 0;
    for (const auto& [range, text] : changes) {
        out.append(textBuffer, from, range.min() - from).append(text);
        from = range.max();
        shift += static_cast<long long>(text.size()) - static_cast<long long>(range.max() - range.min());
        shifts.emplace_back(range.max(), shift);
    }
    out.append(textBuffer, from, std::string::npos);
    if (out == textBuffer) return;
    auto moved = [&](size_t pos) {
        auto next = std::upper_bound(changes.begin(), changes.end(), pos, [](size_t p, const auto& change) { return p < change.first.max(); });
        const size_t index = static_cast<size_t>(next - changes.begin());
        const long long by = index ? shifts[index - 1].second : 0;
        if (next != changes.end() && pos > next->first.min()) pos = std::min(pos, next->first.min() + next->second.size());
        return static_cast<size_t>(static_cast<long long>(pos) + by);
    };
    pushUndo();
    for (SelRange& s : selections_) { s.anchor = moved(s.anchor); s.cursor = moved(s.cursor); }
    textBuffer = std::move(out);
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
    desiredCursorX_ = -1.f;
}

// Runs `change` over every selection, or over the word at a caret that has none.
void Application::replaceSelections(const std::function<std::string(const std::string&)>& change) {
    auto word = [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; };
    for (SelRange& s : selections_) {
        if (s.hasSelection()) continue;
        size_t a = s.cursor, b = s.cursor;
        while (a > 0 && word(textBuffer[a - 1])) --a;
        while (b < textBuffer.size() && word(textBuffer[b])) ++b;
        s = SelRange(a, b);
    }
    std::sort(selections_.begin(), selections_.end(), [](const SelRange& a, const SelRange& b) { return a.min() < b.min(); });
    selections_.erase(std::unique(selections_.begin(), selections_.end(), [](const SelRange& a, const SelRange& b) { return a.min() == b.min() && a.max() == b.max(); }), selections_.end());
    std::vector<std::pair<SelRange, std::string>> changes;
    for (const SelRange& s : selections_) if (s.hasSelection() && (changes.empty() || s.min() >= changes.back().first.max())) changes.emplace_back(s, change(textBuffer.substr(s.min(), s.max() - s.min())));
    replaceRanges(changes);
}

void Application::convertCaseUpper() { replaceSelections([](std::string text) { for (char& c : text) if (static_cast<unsigned char>(c) < 0x80) c = static_cast<char>(std::toupper(c)); return text; }); }

void Application::convertCaseLower() { replaceSelections([](std::string text) { for (char& c : text) if (static_cast<unsigned char>(c) < 0x80) c = static_cast<char>(std::tolower(c)); return text; }); }

void Application::rot13Selection() {
    replaceSelections([](std::string text) {
        for (char& c : text) {
            const char base = c >= 'a' && c <= 'z' ? 'a' : c >= 'A' && c <= 'Z' ? 'A' : '\0';
            if (base) c = static_cast<char>(base + (c - base + 13) % 26);
        }
        return text;
    });
}

void Application::encodeHtmlSelection() {
    replaceSelections([](const std::string& text) {
        std::string out;
        for (char c : text) {
            if (c == '&') out += "&amp;"; else if (c == '<') out += "&lt;"; else if (c == '>') out += "&gt;";
            else if (c == '"') out += "&quot;"; else if (c == '\'') out += "&#39;"; else out += c;
        }
        return out;
    });
}

void Application::evaluateSelection() {
    if (!anySelection()) { pluginStatusText_ = "Select a sum to evaluate"; pluginStatusUntil_ = SDL_GetTicks() + 2500; return; }
    replaceSelections([](const std::string& text) {
        Sum sum{text};
        const double result = sum.add();
        if (!sum.ok || sum.peek() || !std::isfinite(result)) return text;
        char number[64];
        std::snprintf(number, sizeof(number), "%.12g", result);
        return std::string(number);
    });
}

void Application::trimTrailingWhitespace() {
    std::vector<std::pair<SelRange, std::string>> changes;
    for (size_t pos = 0; pos <= textBuffer.size();) {
        const size_t nl = std::min(textBuffer.find('\n', pos), textBuffer.size()), end = nl > pos && textBuffer[nl - 1] == '\r' ? nl - 1 : nl;
        size_t keep = end;
        while (keep > pos && (textBuffer[keep - 1] == ' ' || textBuffer[keep - 1] == '\t')) --keep;
        if (keep < end) changes.emplace_back(SelRange(keep, end), std::string());
        pos = nl + 1;
    }
    replaceRanges(changes);
}

// The web address under `pos`, or an empty string.
std::string Application::linkAt(size_t pos) const {
    pos = std::min(pos, textBuffer.size());
    const size_t start = lineStart(pos), end = lineEnd(start);
    const std::string line = textBuffer.substr(start, end - start);
    for (size_t at = 0; (at = line.find("http", at)) != std::string::npos;) {
        const size_t scheme = line.compare(at, 7, "http://") == 0 ? 7 : line.compare(at, 8, "https://") == 0 ? 8 : 0;
        if (!scheme) { at += 4; continue; }
        size_t stop = std::min(line.find_first_of(" \t\"'<>`{}|\\^", at), line.size());
        while (stop > at + scheme && std::string(".,;:!?)]*").find(line[stop - 1]) != std::string::npos) {
            const auto first = line.begin() + static_cast<std::ptrdiff_t>(at), last = line.begin() + static_cast<std::ptrdiff_t>(stop);
            if (line[stop - 1] == ')' && std::count(first, last, '(') >= std::count(first, last, ')')) break;   // its own bracket
            --stop;
        }
        if (stop > at + scheme && start + at <= pos && pos <= start + stop) return line.substr(at, stop - at);
        at = std::max(stop, at + scheme);
    }
    return {};
}

void Application::openLinkAtCursor() {
    const std::string link = selections_.empty() ? std::string() : linkAt(selections_[0].cursor);
    if (link.empty()) { pluginStatusText_ = "No link here"; pluginStatusUntil_ = SDL_GetTicks() + 2500; return; }
    SDL_OpenURL(link.c_str());
}

void Application::openTerminalIn(const std::string& dir) {
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", "cmd.exe", nullptr, dir.c_str(), SW_SHOWNORMAL);
#else
    (void)dir;
    pluginStatusText_ = "Opening a terminal is only supported on Windows"; pluginStatusUntil_ = SDL_GetTicks() + 3000;
#endif
}

void Application::openTerminalHere() {
    const std::string dir = !openFilePath_.empty() ? fs::path(openFilePath_).parent_path().string() : sidebarRoot_;
    if (!dir.empty()) openTerminalIn(dir);
}

void Application::openInBrowser() {
    if (openFilePath_.empty()) return;
    std::string url = "file:///";
    for (char c : fs::path(openFilePath_).generic_string()) {
        if (std::isalnum(static_cast<unsigned char>(c)) || std::string("/:.-_~").find(c) != std::string::npos) { url += c; continue; }
        char escaped[4];
        std::snprintf(escaped, sizeof(escaped), "%%%02X", static_cast<unsigned char>(c));
        url += escaped;
    }
    SDL_OpenURL(url.c_str());
}

void Application::openContainingFolder() {
    if (openFilePath_.empty()) return;
#ifdef _WIN32
    ShellExecuteA(nullptr, "open", "explorer.exe", ("/select,\"" + openFilePath_ + "\"").c_str(), nullptr, SW_SHOWNORMAL);
#else
    SDL_OpenURL(("file://" + fs::path(openFilePath_).parent_path().string()).c_str());
#endif
}

void Application::renameCurrentFile() {
    if (openFilePath_.empty()) return;
    openPrompt("Rename to", fs::path(openFilePath_).filename().string(), [this, path = openFilePath_](const std::string& name) { renamePath(path, name); });
}
