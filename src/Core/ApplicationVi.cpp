// Vi keys, on with the "vi_mode" setting. Commands are collected in viKeys_ until they are complete, then run on the first caret.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "Settings/SettingsManager.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>

#ifdef None
#undef None
#endif

namespace {

enum class Step { More, Bad, Done };

int charClass(char c, bool big) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (std::isspace(u)) return 0;
    return big || std::isalnum(u) || c == '_' || u >= 0x80 ? 1 : 2;
}

size_t after(const std::string& t, size_t p) {
    if (p >= t.size()) return t.size();
    ++p;
    while (p < t.size() && (static_cast<unsigned char>(t[p]) & 0xC0) == 0x80) ++p;
    return p;
}

size_t before(const std::string& t, size_t p) {
    if (p == 0) return 0;
    --p;
    while (p > 0 && (static_cast<unsigned char>(t[p]) & 0xC0) == 0x80) --p;
    return p;
}

size_t wordForward(const std::string& t, size_t p, bool big) {
    if (p >= t.size()) return p;
    const int kind = charClass(t[p], big);
    while (kind && p < t.size() && charClass(t[p], big) == kind) ++p;
    while (p < t.size() && charClass(t[p], big) == 0) {
        ++p;
        if (p < t.size() && t[p] == '\n' && t[p - 1] == '\n') break;   // an empty line counts as a word
    }
    return p;
}

size_t wordEnd(const std::string& t, size_t p, bool big) {
    ++p;
    while (p < t.size() && charClass(t[p], big) == 0) ++p;
    if (p >= t.size()) return t.empty() ? 0 : t.size() - 1;
    const int kind = charClass(t[p], big);
    while (p + 1 < t.size() && charClass(t[p + 1], big) == kind) ++p;
    return p;
}

size_t wordBack(const std::string& t, size_t p, bool big) {
    while (p > 0 && charClass(t[p - 1], big) == 0) --p;
    if (p == 0) return 0;
    const int kind = charClass(t[p - 1], big);
    while (p > 0 && charClass(t[p - 1], big) == kind) --p;
    return p;
}

size_t matchPair(const std::string& t, size_t p) {
    const char* pairs = "()[]{}";
    const char* found = p < t.size() ? std::strchr(pairs, t[p]) : nullptr;
    if (!found || !*found) return std::string::npos;
    const size_t index = static_cast<size_t>(found - pairs);
    const char other = pairs[index ^ 1], own = t[p];
    int depth = 0;
    if (index % 2 == 0) { for (size_t i = p; i < t.size(); ++i) { if (t[i] == own) ++depth; else if (t[i] == other && --depth == 0) return i; } }
    else for (size_t i = p + 1; i-- > 0;) { if (t[i] == own) ++depth; else if (t[i] == other && --depth == 0) return i; }
    return std::string::npos;
}

int readCount(const std::string& keys, size_t& i) {
    if (i >= keys.size() || keys[i] < '1' || keys[i] > '9') return 0;
    int count = 0;
    while (i < keys.size() && std::isdigit(static_cast<unsigned char>(keys[i]))) count = std::min(99999, count * 10 + (keys[i++] - '0'));
    return count;
}

}  // namespace

bool Application::viCommanding() const { return viOn_ && viMode_ != ViMode::Insert && !binaryView_; }

void Application::loadViSetting() {
    const bool on = SettingsManager::instance().get<bool>("vi_mode", false);
    if (on == viOn_) return;
    viOn_ = on;
    viMode_ = SettingsManager::instance().get<bool>("vi_start_in_command_mode", true) ? ViMode::Normal : ViMode::Insert;
    viKeys_.clear();
}

void Application::toggleViMode() {
    SettingsManager::instance().set("vi_mode", !viOn_);
    SettingsManager::instance().save();
    loadViSetting();
}

const char* Application::viModeName() const {
    return !viOn_ ? "" : viMode_ == ViMode::Insert ? "INSERT MODE" : viMode_ == ViMode::Visual ? "VISUAL MODE" : viMode_ == ViMode::VisualLine ? "VISUAL LINE MODE" : "COMMAND MODE";
}

void Application::viPlace(size_t pos) {
    pos = std::min(pos, textBuffer.size());
    if (viMode_ == ViMode::Normal && pos == lineEnd(lineStart(pos)) && pos > lineStart(pos)) pos = before(textBuffer, pos);
    viCursor_ = pos;
    if (viMode_ == ViMode::Visual) selections_ = {viCursor_ >= viAnchor_ ? SelRange(viAnchor_, after(textBuffer, viCursor_)) : SelRange(after(textBuffer, viAnchor_), viCursor_)};
    else if (viMode_ == ViMode::VisualLine) {
        const size_t lo = lineStart(std::min(viAnchor_, viCursor_)), hi = lineEnd(std::max(viAnchor_, viCursor_));
        selections_ = {viCursor_ >= viAnchor_ ? SelRange(lo, hi) : SelRange(hi, lo)};
    } else selections_ = {SelRange(pos)};
    ensureCursorVisible();
}

void Application::viEnterInsert(size_t pos) {
    viMode_ = ViMode::Insert;
    viInsertAt_ = std::min(pos, textBuffer.size());
    selections_ = {SelRange(viInsertAt_)};
    desiredCursorX_ = -1.f;
    ensureCursorVisible();
}

// Escape: back to command mode from anywhere.
void Application::viLeave() {
    const size_t pos = selections_[0].cursor;
    if (viMode_ == ViMode::Insert) {
        if (!viRepeating_ && !viChange_.empty()) viInserted_ = pos >= viInsertAt_ && pos <= textBuffer.size() ? textBuffer.substr(viInsertAt_, pos - viInsertAt_) : std::string();
        viMode_ = ViMode::Normal;
        viPlace(pos > lineStart(pos) ? before(textBuffer, pos) : pos);
    } else {
        const bool visual = viMode_ != ViMode::Normal;
        viMode_ = ViMode::Normal;
        viPlace(visual ? viCursor_ : pos);
    }
    viKeys_.clear();
    acActive_ = false;
}

void Application::viStore(char reg, const std::string& text, bool lines) {
    if (reg == '_') return;
    if (reg == '+' || reg == '*') SDL_SetClipboardText(text.c_str());
    viRegisters_['"'] = {text, lines};
    if (reg != '"') viRegisters_[reg] = {text, lines};
}

// Reads one motion or text object starting at keys[i]. The range it covers goes from `from` to `to`.
int Application::viReadMotion(const std::string& keys, size_t& i, int count, bool forOperator, size_t pos, ViMotion& m) {
    const std::string& t = textBuffer;
    auto finish = [&](Step step) { return static_cast<int>(step); };
    if (i >= keys.size()) return finish(Step::More);
    const int times = std::max(1, count);
    const size_t ls = lineStart(pos), le = lineEnd(ls);
    auto firstText = [&](size_t start) { const size_t end = lineEnd(start); while (start < end && (t[start] == ' ' || t[start] == '\t')) ++start; return start; };
    auto toLine = [&](long line) { m.lines = true; m.to = firstText(lineStartForLine(static_cast<size_t>(std::clamp(line, 0L, static_cast<long>(totalLines()) - 1)))); };
    m = ViMotion{};
    m.from = m.to = pos;
    const char c = keys[i++];
    const long line = static_cast<long>(lineOfPos(pos));
    auto findChar = [&](char kind, char target, bool again) {
        const bool forward = kind == 'f' || kind == 't', till = kind == 't' || kind == 'T';
        size_t at = pos;
        for (int n = 0; n < times; ++n) {
            size_t next = forward ? at + 1 : at;
            if (till && again && n == 0) { if (forward) ++next; else if (next > ls) --next; }
            if (forward) { while (next < le && t[next] != target) ++next; if (next >= le) return false; at = next; }
            else { bool found = false; while (next > ls) { --next; if (t[next] == target) { found = true; break; } } if (!found) return false; at = next; }
        }
        m.to = till ? (forward ? at - 1 : at + 1) : at;
        m.inclusive = forward;
        return true;
    };
    auto countedWords = [&](size_t (*step)(const std::string&, size_t, bool), bool big) { for (int n = 0; n < times; ++n) m.to = step(t, m.to, big); };
    if (forOperator && (c == 'i' || c == 'a')) {
        if (i >= keys.size()) return finish(Step::More);
        const bool around = c == 'a';
        const char kind = keys[i++];
        m.object = true;
        if (kind == 'w' || kind == 'W') {
            if (ls == le) return finish(Step::Bad);
            size_t a = std::min(pos, le - 1), b = a;
            const int own = charClass(t[a], kind == 'W');
            while (a > ls && charClass(t[a - 1], kind == 'W') == own) --a;
            while (b < le && charClass(t[b], kind == 'W') == own) ++b;
            if (around) { const size_t end = b; while (b < le && charClass(t[b], true) == 0) ++b; if (b == end) while (a > ls && charClass(t[a - 1], true) == 0) --a; }
            m.from = a; m.to = b;
            return finish(Step::Done);
        }
        if (kind == '"' || kind == '\'' || kind == '`') {
            size_t open = std::string::npos;
            for (size_t p = ls; p < le; ++p) {
                if (t[p] == '\\') { ++p; continue; }
                if (t[p] != kind) continue;
                if (open == std::string::npos) { open = p; continue; }
                if (pos <= p) { m.from = open + (around ? 0 : 1); m.to = p + (around ? 1 : 0); return finish(Step::Done); }
                open = std::string::npos;
            }
            return finish(Step::Bad);
        }
        if (kind == 'p') {
            auto blank = [&](long l) { const size_t s = lineStartForLine(static_cast<size_t>(l)); return firstText(s) == lineEnd(s); };
            const long lines = static_cast<long>(totalLines());
            const bool own = blank(line);
            long a = line, b = line;
            while (a > 0 && blank(a - 1) == own) --a;
            while (b + 1 < lines && blank(b + 1) == own) ++b;
            if (around) while (b + 1 < lines && blank(b + 1) != own) ++b;
            m.lines = true; m.from = lineStartForLine(static_cast<size_t>(a)); m.to = lineStartForLine(static_cast<size_t>(b));
            return finish(Step::Done);
        }
        const char open = kind == '(' || kind == ')' || kind == 'b' ? '(' : kind == '[' || kind == ']' ? '[' : kind == '{' || kind == '}' || kind == 'B' ? '{' : '\0';
        if (!open) return finish(Step::Bad);
        for (size_t p = std::min(pos, t.size() ? t.size() - 1 : 0) + 1; p-- > 0;) {
            if (p >= t.size() || t[p] != open) continue;
            const size_t close = matchPair(t, p);
            if (close == std::string::npos || close < pos) continue;
            m.from = p + (around ? 0 : 1); m.to = close + (around ? 1 : 0);
            return finish(Step::Done);
        }
        return finish(Step::Bad);
    }
    switch (c) {
        case 'h': for (int n = 0; n < times && m.to > ls; ++n) m.to = before(t, m.to); break;
        case 'l': case ' ': for (int n = 0; n < times && m.to < le; ++n) m.to = after(t, m.to); break;
        case 'j': case 'k': {
            const long by = c == 'j' ? times : -times;
            m.lines = true; m.keepX = true;
            m.to = forOperator ? lineStartForLine(static_cast<size_t>(std::clamp(line + by, 0L, static_cast<long>(totalLines()) - 1))) : stepRows(pos, by, desiredCursorX_);
            break;
        }
        case '+': case '\n': toLine(line + times); break;
        case '-': toLine(line - times); break;
        case '_': toLine(line + times - 1); break;
        case '0': m.to = ls; break;
        case '^': m.to = firstText(ls); break;
        case '$': m.to = lineEnd(lineStartForLine(static_cast<size_t>(std::min(line + times - 1, static_cast<long>(totalLines()) - 1)))); break;
        case '|': m.to = std::min(le, ls + static_cast<size_t>(times - 1)); break;
        case 'w': case 'W': countedWords(wordForward, c == 'W'); if (forOperator && m.to > le && pos < le && times == 1) m.to = le; break;
        case 'b': case 'B': countedWords(wordBack, c == 'B'); break;
        case 'e': case 'E': countedWords(wordEnd, c == 'E'); m.inclusive = true; break;
        case 'G': toLine(count ? count - 1 : static_cast<long>(totalLines()) - 1); m.jump = true; break;
        case 'H': case 'M': case 'L': {
            syncRows();
            const EditorArea area = editorArea();
            const float step = fontAtlas().lineHeight();
            const long top = static_cast<long>((scrollY_ + step - 1.f) / step), rows = std::max(1L, static_cast<long>((area.bottom - area.originY) / step));
            const long row = c == 'H' ? top + times - 1 : c == 'M' ? top + rows / 2 : top + rows - times;
            toLine(static_cast<long>(rowAt(static_cast<size_t>(std::max(0L, row))).line));
            break;
        }
        case '{': case '}': {
            long l = line;
            const long lines = static_cast<long>(totalLines());
            auto blank = [&](long at) { const size_t s = lineStartForLine(static_cast<size_t>(at)); return lineEnd(s) == s; };
            for (int n = 0; n < times; ++n) {
                const long by = c == '}' ? 1 : -1;
                while (l > 0 - (by > 0) && l + by >= 0 && l + by < lines && blank(l)) l += by;
                while (l + by >= 0 && l + by < lines && !blank(l)) l += by;
            }
            m.to = c == '}' && !blank(l) ? t.size() : lineStartForLine(static_cast<size_t>(l));
            break;
        }
        case '%': {
            size_t p = pos;
            while (p < le && !std::strchr("()[]{}", t[p])) ++p;
            const size_t other = p < le ? matchPair(t, p) : std::string::npos;
            if (other == std::string::npos) return finish(Step::Bad);
            m.to = other; m.inclusive = true; m.jump = true;
            break;
        }
        case 'f': case 'F': case 't': case 'T':
            if (i >= keys.size()) return finish(Step::More);
            viFind_ = c; viFindChar_ = keys[i++];
            if (!findChar(viFind_, viFindChar_, false)) return finish(Step::Bad);
            break;
        case ';': case ',': {
            if (!viFind_) return finish(Step::Bad);
            const char back = static_cast<char>(std::isupper(static_cast<unsigned char>(viFind_)) ? std::tolower(viFind_) : std::toupper(viFind_));
            if (!findChar(c == ';' ? viFind_ : back, viFindChar_, true)) return finish(Step::Bad);
            break;
        }
        case '\'': case '`': {
            if (i >= keys.size()) return finish(Step::More);
            const auto mark = viMarks_.find({activeTab_, keys[i++]});
            if (mark == viMarks_.end()) return finish(Step::Bad);
            m.to = std::min(mark->second, t.size()); m.jump = true;
            if (c == '\'') toLine(static_cast<long>(lineOfPos(m.to)));
            break;
        }
        case 'n': case 'N': case '*': case '#': {
            const std::vector<SelRange> kept = selections_;
            selections_ = {SelRange(pos)};
            for (int n = 0; n < times; ++n) {
                if (c == '*' || c == '#') findUnder(c == '*');
                else { if (n == 0) selections_ = {SelRange(pos, c == 'n' ? after(t, pos) : pos)}; if (c == 'n') findNext(); else findPrevious(); }
            }
            m.to = selections_[0].min(); m.jump = true;
            selections_ = kept;
            break;
        }
        case 'g': {
            if (i >= keys.size()) return finish(Step::More);
            const char next = keys[i++];
            if (next == 'g') { toLine(count ? count - 1 : 0); m.jump = true; }
            else if (next == '_') { m.to = le; while (m.to > ls && (t[m.to - 1] == ' ' || t[m.to - 1] == '\t')) --m.to; if (m.to > ls) m.to = before(t, m.to); m.inclusive = true; }
            else if (next == 'j' || next == 'k') { m.keepX = true; m.to = stepRows(pos, next == 'j' ? times : -times, desiredCursorX_); }
            else return finish(Step::Bad);
            break;
        }
        default: return finish(Step::Bad);
    }
    return finish(Step::Done);
}

// Applies an operator to [a, b). `lines` means a and b sit on the first and last line of whole lines.
void Application::viOperate(const std::string& op, char reg, size_t a, size_t b, bool lines) {
    if (b < a) std::swap(a, b);
    b = std::min(b, textBuffer.size());
    if (lines) { a = lineStart(a); b = lineEnd(b); }
    const std::string text = textBuffer.substr(a, b - a) + (lines ? "\n" : "");
    const size_t firstLine = lineOfPos(a);
    viMode_ = ViMode::Normal;
    if (op == "y") { viStore(reg, text, lines); viPlace(a); return; }
    if (op == "c") {
        viStore(reg, text, lines);
        if (lines) while (a < b && (textBuffer[a] == ' ' || textBuffer[a] == '\t')) ++a;   // changing a line keeps its indent
        selections_ = {SelRange(a)};
        if (b > a) replaceRanges({{SelRange(a, b), std::string()}});
        viEnterInsert(a);
        return;
    }
    if (op == "d") {
        viStore(reg, text, lines);
        if (lines) {
            const size_t nl = textBuffer.find('\n', b);
            if (nl != std::string::npos) b = nl + 1;
            else if (a > 0) { --a; if (a > 0 && textBuffer[a - 1] == '\r') --a; b = textBuffer.size(); }
        }
        selections_ = {SelRange(a)};
        if (b > a) replaceRanges({{SelRange(a, b), std::string()}});
        if (lines) { a = lineStartForLine(std::min(firstLine, totalLines() - 1)); const size_t end = lineEnd(a); while (a < end && (textBuffer[a] == ' ' || textBuffer[a] == '\t')) ++a; }
        viPlace(a);
        return;
    }
    selections_ = {SelRange(a, b)};
    if (op == ">") indentSelection();
    else if (op == "<") unindentSelection();
    else if (op == "=") reindent();
    else {
        std::string changed = text.substr(0, b - a);
        for (char& c : changed) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (u < 0x80) c = static_cast<char>(op == "gU" ? std::toupper(u) : op == "gu" ? std::tolower(u) : std::isupper(u) ? std::tolower(u) : std::toupper(u));
        }
        replaceRanges({{SelRange(a, b), changed}});
    }
    size_t at = op.size() == 2 && !lines ? a : lineStartForLine(firstLine);
    if (op.size() == 1) { const size_t end = lineEnd(at); while (at < end && (textBuffer[at] == ' ' || textBuffer[at] == '\t')) ++at; }
    viPlace(at);
}

void Application::viPaste(char reg, bool afterCaret, int count) {
    std::string text;
    bool lines = false;
    if (reg == '+' || reg == '*') { if (char* clip = SDL_GetClipboardText()) { text = clip; SDL_free(clip); } lines = !text.empty() && text.back() == '\n'; }
    else if (auto found = viRegisters_.find(reg); found != viRegisters_.end()) { text = found->second.first; lines = found->second.second; }
    if (text.empty()) return;
    std::string all;
    for (int n = 0; n < count; ++n) all += text;
    const bool visual = viMode_ != ViMode::Normal;
    size_t at = selections_[0].cursor;
    if (visual) {
        const SelRange s = selections_[0];
        const std::string old = textBuffer.substr(s.min(), s.max() - s.min());
        const bool wasLines = viMode_ == ViMode::VisualLine;
        viMode_ = ViMode::Normal;
        if (lines && wasLines) all.pop_back(); else if (lines) all = "\n" + all;
        replaceRanges({{s, all}});
        viStore('"', old + (wasLines ? "\n" : ""), wasLines);
        viPlace(s.min());
        return;
    }
    if (lines) {
        at = afterCaret ? lineEnd(at) : lineStart(at);
        if (afterCaret) { all.pop_back(); all = "\n" + all; }
        replaceRanges({{SelRange(at, at), all}});
        size_t to = lineStart(at + (afterCaret ? 1 : 0));
        while (to < textBuffer.size() && (textBuffer[to] == ' ' || textBuffer[to] == '\t')) ++to;
        viPlace(to);
        return;
    }
    if (afterCaret && at < lineEnd(at)) at = after(textBuffer, at);
    replaceRanges({{SelRange(at, at), all}});
    viPlace(all.find('\n') != std::string::npos ? at : at + all.size() - 1);
}

void Application::viColon(const std::string& command) {
    const size_t start = command.find_first_not_of(" :");
    const std::string c = start == std::string::npos ? std::string() : command.substr(start);
    if (c.empty()) return;
    if (std::isdigit(static_cast<unsigned char>(c[0]))) { recordJump(); viPlace(lineStartForLine(static_cast<size_t>(std::max(1, std::atoi(c.c_str())) - 1))); return; }
    if (c == "$") { recordJump(); viPlace(lineStartForLine(totalLines() - 1)); return; }
    if (c == "w") saveFile();
    else if (c == "wa") saveAll();
    else if (c == "q") closeCurrentTab();
    else if (c == "q!") { dirty_ = false; if (activeTab_ < tabs_.size()) tabs_[activeTab_].dirty = false; closeCurrentTab(); }
    else if (c == "wq" || c == "x") { saveFile(); if (!dirty_) closeCurrentTab(); }
    else if (c == "qa") closeWindow();
    else if (c == "e!") revertFile();
    else if (c == "vs" || c == "vsplit") splitView();
    else if (c == "bn") nextTab();
    else if (c == "bp") previousTab();
    else if (c == "noh") { find_.query.clear(); findAllMatches(); }
    else { pluginStatusText_ = "Not a command: " + c; pluginStatusUntil_ = SDL_GetTicks() + 3000; }
}

// Runs viKeys_ once it holds a whole command.
void Application::viRun() {
    const std::string keys = viKeys_;
    const bool visual = viMode_ != ViMode::Normal;
    size_t i = 0;
    char reg = '"';
    if (keys[0] == '"') { if (keys.size() < 3) return; reg = keys[1]; i = 2; }
    int count = readCount(keys, i);
    if (i >= keys.size()) return;
    const size_t pos = std::min(visual ? viCursor_ : selections_[0].cursor, textBuffer.size()), ls = lineStart(pos), le = lineEnd(ls);
    const int times = std::max(1, count);
    auto done = [&] { viKeys_.clear(); };
    auto changed = [&] { if (!viRepeating_) { viChange_ = keys; viInserted_.clear(); } viKeys_.clear(); };
    const char c = keys[i];
    // operators
    std::string op;
    if (std::strchr("dcy<>=", c)) op = std::string(1, c);
    else if (c == 'g') { if (i + 1 >= keys.size()) return; if (std::strchr("uU~", keys[i + 1])) op = keys.substr(i, 2); }
    if (!op.empty()) {
        i += op.size();
        const bool edits = op != "y";
        if (visual) { const bool lines = viMode_ == ViMode::VisualLine; const SelRange s = selections_[0]; if (edits) changed(); else done(); viOperate(op, reg, s.min(), s.max(), lines || (op.size() == 1 && std::strchr("<>=", op[0]))); return; }
        const int inner = readCount(keys, i);
        if (i >= keys.size()) return;
        const int total = std::max(1, count) * std::max(1, inner);
        ViMotion m;
        if (keys[i] == op.back()) {
            m.lines = true; m.from = ls;
            m.to = lineStartForLine(std::min(lineOfPos(pos) + static_cast<size_t>(total) - 1, totalLines() - 1));
        } else {
            std::string rest = keys;
            if (op == "c" && (rest[i] == 'w' || rest[i] == 'W') && pos < le && charClass(textBuffer[pos], false)) rest[i] = rest[i] == 'w' ? 'e' : 'E';   // cw stops at the end of the word
            const size_t from = rest[i] == 'e' && op == "c" && pos > 0 && keys[i] == 'w' ? pos - 1 : pos;
            const Step step = static_cast<Step>(viReadMotion(rest, i, count || inner ? total : 0, true, from, m));
            if (step == Step::More) return;
            if (step == Step::Bad) { done(); return; }
            if (!m.object) m.from = pos;
            if (m.from > m.to) std::swap(m.from, m.to);
            if (m.inclusive) m.to = after(textBuffer, m.to);
        }
        if (edits) changed(); else done();
        viOperate(op, reg, m.from, m.to, m.lines);
        return;
    }
    // commands
    const size_t rest = i + 1;
    const bool hasNext = rest < keys.size();
    switch (c) {
        case 'i': case 'a':
            if (visual) break;   // a text object
            changed(); viEnterInsert(c == 'a' && pos < le ? after(textBuffer, pos) : pos); return;
        case 'I': { size_t at = ls; while (at < le && (textBuffer[at] == ' ' || textBuffer[at] == '\t')) ++at; changed(); viEnterInsert(visual ? selections_[0].min() : at); return; }
        case 'A': changed(); viEnterInsert(visual ? selections_[0].max() : le); return;
        case 'o': case 'O':
            if (visual) { std::swap(viAnchor_, viCursor_); done(); viPlace(viCursor_); return; }
            changed();
            viMode_ = ViMode::Insert;
            selections_ = {SelRange(pos)};
            if (c == 'o') insertLineAfter(); else insertLineBefore();
            viInsertAt_ = selections_[0].cursor;
            return;
        case 'v': case 'V': {
            const ViMode mode = c == 'v' ? ViMode::Visual : ViMode::VisualLine;
            done();
            if (viMode_ == mode) { viMode_ = ViMode::Normal; viPlace(pos); return; }
            if (!visual) viAnchor_ = pos;
            viMode_ = mode; viPlace(pos);
            return;
        }
        case 'x': case 's': case 'X': case 'S': case 'D': case 'C': case 'Y': {
            const bool lines = viMode_ == ViMode::VisualLine || (!visual && (c == 'S' || c == 'Y')) || (visual && std::isupper(static_cast<unsigned char>(c)));
            size_t a = pos, b = pos;
            if (visual) { a = selections_[0].min(); b = selections_[0].max(); }
            else if (c == 'x' || c == 's') { for (int n = 0; n < times && b < le; ++n) b = after(textBuffer, b); }
            else if (c == 'X') { for (int n = 0; n < times && a > ls; ++n) a = before(textBuffer, a); }
            else if (c == 'D' || c == 'C') b = le;
            else b = lineStartForLine(std::min(lineOfPos(pos) + static_cast<size_t>(times) - 1, totalLines() - 1));
            if (c == 'Y') done(); else changed();
            viOperate(c == 'Y' ? "y" : c == 's' || c == 'S' || c == 'C' ? "c" : "d", reg, a, b, lines);
            return;
        }
        case 'p': case 'P': changed(); viPaste(reg, c == 'p', times); return;
        case 'u': case 'U':
            if (visual) { const SelRange s = selections_[0]; changed(); viOperate(c == 'u' ? "gu" : "gU", reg, s.min(), s.max(), viMode_ == ViMode::VisualLine); return; }
            done(); for (int n = 0; n < times; ++n) doUndo(); viPlace(selections_[0].min()); return;
        case '~': {
            size_t a = pos, b = pos;
            if (visual) { a = selections_[0].min(); b = selections_[0].max(); } else for (int n = 0; n < times && b < le; ++n) b = after(textBuffer, b);
            changed(); viOperate("g~", reg, a, b, false); if (!visual) viPlace(b); return;
        }
        case 'r': {
            if (!hasNext) return;
            size_t a = pos, b = pos;
            if (visual) { a = selections_[0].min(); b = selections_[0].max(); } else for (int n = 0; n < times; ++n) { if (b >= le) { done(); return; } b = after(textBuffer, b); }
            std::string out;
            for (size_t at = a; at < b; at = after(textBuffer, at)) out += textBuffer[at] == '\n' ? std::string("\n") : keys.substr(rest);
            changed(); viMode_ = ViMode::Normal; replaceRanges({{SelRange(a, b), out}}); viPlace(visual ? a : a + out.size() - (keys.size() - rest));
            return;
        }
        case 'J': {
            const size_t first = lineOfPos(visual ? selections_[0].min() : pos), last = visual ? lineOfPos(selections_[0].max()) : first + static_cast<size_t>(std::max(2, count)) - 1;
            changed(); viMode_ = ViMode::Normal;
            size_t at = pos;
            for (size_t n = first; n < std::max(last, first + 1) && first + 1 < totalLines(); ++n) {
                at = lineEnd(lineStartForLine(first));
                size_t next = lineStartForLine(first + 1);
                while (next < textBuffer.size() && (textBuffer[next] == ' ' || textBuffer[next] == '\t')) ++next;
                replaceRanges({{SelRange(at, next), at > 0 && textBuffer[at - 1] != ' ' && next < textBuffer.size() && textBuffer[next] != ')' ? " " : ""}});
            }
            viPlace(at);
            return;
        }
        case '.': {
            done();
            if (viChange_.empty()) return;
            viRepeating_ = true;
            const std::string inserted = viInserted_;
            for (int n = 0; n < times; ++n) { viKeys_ = viChange_; viRun(); if (viMode_ == ViMode::Insert) { if (!inserted.empty()) insertText(inserted); viLeave(); } }
            viRepeating_ = false; viKeys_.clear();
            return;
        }
        case 'm': if (!hasNext) return; viMarks_[{activeTab_, keys[rest]}] = pos; done(); return;
        case 'z': {
            if (!hasNext) return;
            const char next = keys[rest];
            done();
            const float step = fontAtlas().lineHeight();
            syncRows();
            const EditorArea area = editorArea();
            if (next == 'z' || next == '.') showAtCenter();
            else if (next == 't' || next == '\n') scrollY_ = std::min(static_cast<float>(rowOfPos(pos)) * step, maxScrollY());
            else if (next == 'b' || next == '-') scrollY_ = std::max(0.f, static_cast<float>(rowOfPos(pos) + 1) * step - (area.bottom - area.originY));
            else if (next == 'c') foldCurrent(); else if (next == 'o') unfoldCurrent(); else if (next == 'a') toggleFold(lineOfPos(pos));
            else if (next == 'M') foldAll(); else if (next == 'R') unfoldAll();
            return;
        }
        case '/': case '?': done(); viMode_ = ViMode::Normal; commandFind(); return;
        case ':': done(); openPrompt(":", "", [this](const std::string& text) { viColon(text); }); return;
        case 'g':
            if (hasNext && keys[rest] == 't') { done(); nextTab(); return; }
            if (hasNext && keys[rest] == 'T') { done(); previousTab(); return; }
            if (hasNext && keys[rest] == 'd') { done(); gotoDefinition(); return; }
            break;
        default: break;
    }
    ViMotion m;
    const Step step = static_cast<Step>(viReadMotion(keys, i, count, visual, pos, m));
    if (step == Step::More) return;
    done();
    if (step == Step::Bad) return;
    if (m.jump) recordJump();
    if (!m.keepX) desiredCursorX_ = -1.f;
    if (m.object && visual) { viAnchor_ = m.from; viMode_ = m.lines ? ViMode::VisualLine : ViMode::Visual; if (!m.lines && m.to > m.from) m.to = before(textBuffer, m.to); }
    viPlace(m.to);
}

// Returns true when the event belongs to a vi command. Everything typed in insert mode goes to the editor as usual.
bool Application::handleViEvent(const SDL_Event& e) {
    if (!viOn_ || binaryView_ || selections_.empty() || pendingCtrlK_ || !pendingChordKey_.empty()) return false;
    const bool visual = viMode_ == ViMode::Visual || viMode_ == ViMode::VisualLine;
    if (viMode_ == ViMode::Normal && selections_[0].hasSelection()) {   // selected with the mouse or by another command
        const SelRange s = selections_[0];
        viMode_ = ViMode::Visual;
        viAnchor_ = s.anchor < s.cursor ? s.anchor : before(textBuffer, s.anchor);
        viCursor_ = s.anchor < s.cursor ? before(textBuffer, s.cursor) : s.cursor;
    } else if (visual && !selections_[0].hasSelection() && lineEnd(selections_[0].cursor) != lineStart(selections_[0].cursor)) viMode_ = ViMode::Normal;
    if (e.type == SDL_TEXTINPUT) {
        if (viMode_ == ViMode::Insert) return false;
        viKeys_ += e.text.text;
        viRun();
        return true;
    }
    if (e.type != SDL_KEYDOWN) return false;
    const auto sym = e.key.keysym.sym;
    const auto mod = e.key.keysym.mod;
    const bool ctrl = (mod & KMOD_CTRL) && !(mod & (KMOD_ALT | KMOD_SHIFT));
    if (sym == SDLK_ESCAPE || (ctrl && sym == SDLK_LEFTBRACKET)) {
        if (acActive_ && viMode_ == ViMode::Insert) return false;
        viLeave();
        return true;
    }
    if (viMode_ == ViMode::Insert) return false;
    if (ctrl && SettingsManager::instance().get<bool>("vi_ctrl_keys", false)) {
        const EditorArea area = editorArea();
        const float step = fontAtlas().lineHeight();
        const long page = std::max(1L, static_cast<long>((area.bottom - area.originY) / step));
        long by = 0;
        if (sym == SDLK_d) by = page / 2; else if (sym == SDLK_u) by = -page / 2; else if (sym == SDLK_f) by = page - 2; else if (sym == SDLK_b) by = 2 - page;
        if (by) {
            const size_t to = stepRows(viMode_ == ViMode::Normal ? selections_[0].cursor : viCursor_, by, desiredCursorX_);
            scrollY_ = std::clamp(scrollY_ + static_cast<float>(by) * step, 0.f, maxScrollY());
            viPlace(to);
            return true;
        }
        if (sym == SDLK_r) { doRedo(); viPlace(selections_[0].min()); return true; }
        if (sym == SDLK_e || sym == SDLK_y) { scrollY_ = std::clamp(scrollY_ + (sym == SDLK_e ? step : -step), 0.f, maxScrollY()); return true; }
    }
    if (mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) return false;
    const char key = sym == SDLK_LEFT || sym == SDLK_BACKSPACE ? 'h' : sym == SDLK_RIGHT ? 'l' : sym == SDLK_UP ? 'k' : sym == SDLK_DOWN ? 'j' : sym == SDLK_HOME ? '0' : sym == SDLK_END ? '$' : sym == SDLK_DELETE ? 'x' : sym == SDLK_RETURN || sym == SDLK_KP_ENTER ? '\n' : '\0';
    if (key) { viKeys_ += key; viRun(); return true; }
    return sym < 0x80 || sym == SDLK_TAB;   // the character itself follows as text
}
