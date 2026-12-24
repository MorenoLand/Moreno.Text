#include "Terminal/TerminalScreen.h"
#include <algorithm>
#include <cstdio>
#include <iterator>

namespace {

struct Range { uint32_t from, to; };

bool inRanges(const Range* begin, const Range* end, uint32_t cp) {
    const Range* it = std::upper_bound(begin, end, cp, [](uint32_t value, const Range& r) { return value < r.from; });
    return it != begin && cp <= std::prev(it)->to;
}

const Range kZero[] = {
    {0x300, 0x36F}, {0x483, 0x489}, {0x591, 0x5BD}, {0x610, 0x61A}, {0x64B, 0x65F}, {0x1AB0, 0x1AFF}, {0x1DC0, 0x1DFF}, {0x200B, 0x200F},
    {0x2028, 0x202E}, {0x2060, 0x2064}, {0x20D0, 0x20FF}, {0xFE00, 0xFE0F}, {0xFE20, 0xFE2F}, {0xFEFF, 0xFEFF}, {0xE0100, 0xE01EF}
};
const Range kWide[] = {
    {0x1100, 0x115F}, {0x231A, 0x231B}, {0x2329, 0x232A}, {0x23E9, 0x23EC}, {0x23F0, 0x23F0}, {0x23F3, 0x23F3}, {0x25FD, 0x25FE}, {0x2614, 0x2615},
    {0x2648, 0x2653}, {0x267F, 0x267F}, {0x2693, 0x2693}, {0x26A1, 0x26A1}, {0x26AA, 0x26AB}, {0x26BD, 0x26BE}, {0x26C4, 0x26C5}, {0x26CE, 0x26CE},
    {0x26D4, 0x26D4}, {0x26EA, 0x26EA}, {0x26F2, 0x26F3}, {0x26F5, 0x26F5}, {0x26FA, 0x26FA}, {0x26FD, 0x26FD}, {0x2705, 0x2705}, {0x270A, 0x270B},
    {0x2728, 0x2728}, {0x274C, 0x274C}, {0x274E, 0x274E}, {0x2753, 0x2755}, {0x2757, 0x2757}, {0x2795, 0x2797}, {0x27B0, 0x27B0}, {0x27BF, 0x27BF},
    {0x2B1B, 0x2B1C}, {0x2B50, 0x2B50}, {0x2B55, 0x2B55}, {0x2E80, 0x303E}, {0x3041, 0x4DBF}, {0x4E00, 0xA4CF}, {0xA960, 0xA97F}, {0xAC00, 0xD7A3},
    {0xF900, 0xFAFF}, {0xFE30, 0xFE6F}, {0xFF00, 0xFF60}, {0xFFE0, 0xFFE6}, {0x1F004, 0x1F004}, {0x1F0CF, 0x1F0CF}, {0x1F18E, 0x1F18E}, {0x1F191, 0x1F19A},
    {0x1F200, 0x1F320}, {0x1F32D, 0x1F335}, {0x1F337, 0x1F37C}, {0x1F37E, 0x1F393}, {0x1F3A0, 0x1F3CA}, {0x1F3CF, 0x1F3D3}, {0x1F3E0, 0x1F3F0}, {0x1F3F4, 0x1F3F4},
    {0x1F3F8, 0x1F43E}, {0x1F440, 0x1F440}, {0x1F442, 0x1F4FC}, {0x1F4FF, 0x1F53D}, {0x1F54B, 0x1F54E}, {0x1F550, 0x1F567}, {0x1F57A, 0x1F57A}, {0x1F595, 0x1F596},
    {0x1F5A4, 0x1F5A4}, {0x1F5FB, 0x1F64F}, {0x1F680, 0x1F6C5}, {0x1F6CC, 0x1F6CC}, {0x1F6D0, 0x1F6D2}, {0x1F6D5, 0x1F6D7}, {0x1F6EB, 0x1F6EC}, {0x1F6F4, 0x1F6FC},
    {0x1F7E0, 0x1F7EB}, {0x1F90C, 0x1F93A}, {0x1F93C, 0x1F945}, {0x1F947, 0x1F9FF}, {0x1FA70, 0x1FAFF}, {0x20000, 0x2FFFD}, {0x30000, 0x3FFFD}
};

// The line drawing set, for the characters from ` to ~.
const uint32_t kLineDrawing[] = {
    0x25C6, 0x2592, 0x2409, 0x240C, 0x240D, 0x240A, 0xB0, 0xB1, 0x2424, 0x240B, 0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x23BA,
    0x23BB, 0x2500, 0x23BC, 0x23BD, 0x251C, 0x2524, 0x2534, 0x252C, 0x2502, 0x2264, 0x2265, 0x3C0, 0x2260, 0xA3, 0xB7
};

constexpr size_t kLongestString = 64 * 1024;

}  // namespace

void TerminalScreen::appendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { out += static_cast<char>(0xE0 | (cp >> 12)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else { out += static_cast<char>(0xF0 | (cp >> 18)); out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F)); out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
}

int TerminalScreen::charWidth(uint32_t cp) {
    if (cp < 0x300) return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) ? 0 : 1;
    if (inRanges(std::begin(kZero), std::end(kZero), cp)) return 0;
    return inRanges(std::begin(kWide), std::end(kWide), cp) ? 2 : 1;
}

TerminalScreen::TerminalScreen(int cols, int rows, size_t historyLimit) : cols_(std::max(2, cols)), rows_(std::max(1, rows)), historyLimit_(historyLimit) { reset(); }

void TerminalScreen::reset() {
    screen_.assign(static_cast<size_t>(rows_), Line{});
    other_.clear();
    x_ = y_ = top_ = 0; bottom_ = rows_ - 1;
    fg_ = bg_ = 0; attrs_ = 0;
    pendingWrap_ = insert_ = origin_ = newLineMode_ = false; autoWrap_ = cursorVisible_ = true;
    alt_ = appCursor_ = bracketedPaste_ = focusEvents_ = sgrMouse_ = false;
    mouseMode_ = cursorStyle_ = 0;
    lineDrawing_[0] = lineDrawing_[1] = false; charset_ = 0;
    tabs_.assign(static_cast<size_t>(cols_), false);
    for (int i = 8; i < cols_; i += 8) tabs_[static_cast<size_t>(i)] = true;
    saved_[0] = saved_[1] = Saved{};
}

void TerminalScreen::clearHistory() { dropped_ += static_cast<long long>(history_.size()); history_.clear(); }

const TerminalScreen::Line& TerminalScreen::line(long long number) const {
    static const Line none;
    const long long at = number - dropped_, kept = static_cast<long long>(history_.size());
    if (at < 0 || at >= kept + rows_) return none;
    return at < kept ? history_[static_cast<size_t>(at)] : screen_[static_cast<size_t>(at - kept)];
}

TerminalScreen::Line& TerminalScreen::row(int y) {
    Line& l = screen_[static_cast<size_t>(std::clamp(y, 0, rows_ - 1))];
    if (l.cells.size() < static_cast<size_t>(cols_)) l.cells.resize(static_cast<size_t>(cols_));
    return l;
}

void TerminalScreen::pushHistory(Line&& l) {
    if (historyLimit_ == 0) return;
    if (!l.wrapped) while (!l.cells.empty() && l.cells.back().cp == ' ' && l.cells.back().bg == 0 && l.cells.back().attrs == 0) l.cells.pop_back();
    l.cells.shrink_to_fit();
    history_.push_back(std::move(l));
    if (history_.size() > historyLimit_) { history_.pop_front(); ++dropped_; }
}

void TerminalScreen::resize(int cols, int rows) {
    cols = std::max(2, cols); rows = std::max(1, rows);
    if (cols == cols_ && rows == rows_) return;
    auto fit = [&](std::vector<Line>& lines, int& y, bool keep) {
        while (static_cast<int>(lines.size()) > rows) {
            if (y < static_cast<int>(lines.size()) - 1) { lines.pop_back(); continue; }
            if (keep) pushHistory(std::move(lines.front()));
            lines.erase(lines.begin());
            if (y > 0) --y;
        }
        lines.resize(static_cast<size_t>(rows));
        y = std::clamp(y, 0, rows - 1);
    };
    fit(screen_, y_, !alt_);
    if (alt_) fit(other_, otherY_, true);
    if (cols > cols_) for (int i = cols_; i < cols; ++i) tabs_.push_back(i % 8 == 0);
    tabs_.resize(static_cast<size_t>(cols));
    cols_ = cols; rows_ = rows;
    x_ = std::min(x_, cols - 1); otherX_ = std::min(otherX_, cols - 1);
    top_ = 0; bottom_ = rows - 1; pendingWrap_ = false;
}

// ── writing ──

void TerminalScreen::feed(std::string_view bytes) {
    for (const char ch : bytes) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (state_ == State::String) {
            if (c == 0x07) { osc(); state_ = State::Text; }
            else if (c == 0x1B) state_ = State::StringEscape;
            else if (c == 0x18 || c == 0x1A) { seq_.clear(); state_ = State::Text; }
            else if (seq_.size() < kLongestString) seq_ += ch;
            continue;
        }
        if (state_ == State::StringEscape) {
            if (c == '\\') { osc(); state_ = State::Text; continue; }
            seq_.clear(); state_ = State::Escape;   // the string was cut off by another sequence
        }
        if (state_ == State::Text) {
            if (utf8Left_ > 0) {
                if ((c & 0xC0) == 0x80) {
                    utf8_ = (utf8_ << 6) | (c & 0x3F);
                    if (--utf8Left_ == 0) put(utf8_ < utf8Min_ || utf8_ > 0x10FFFF || (utf8_ >= 0xD800 && utf8_ < 0xE000) ? 0xFFFD : utf8_);
                    continue;
                }
                utf8Left_ = 0;
                put(0xFFFD);
            }
            if (c >= 0x20 && c < 0x7F) put(c);
            else if (c < 0x20) control(c);
            else if (c >= 0xC2 && c < 0xE0) { utf8_ = c & 0x1F; utf8Left_ = 1; utf8Min_ = 0x80; }
            else if (c >= 0xE0 && c < 0xF0) { utf8_ = c & 0x0F; utf8Left_ = 2; utf8Min_ = 0x800; }
            else if (c >= 0xF0 && c < 0xF5) { utf8_ = c & 0x07; utf8Left_ = 3; utf8Min_ = 0x10000; }
            else if (c != 0x7F) put(0xFFFD);
            continue;
        }
        if (c < 0x20) { control(c); continue; }   // control characters also work in the middle of a sequence
        if (state_ == State::Escape) { escape(c); continue; }
        if (state_ == State::Charset) { if (charsetSlot_ < 2) lineDrawing_[charsetSlot_] = c == '0'; state_ = State::Text; continue; }
        if (state_ == State::EscapeSkip) { state_ = State::Text; continue; }
        if (c >= 0x40 && c <= 0x7E) { state_ = State::Text; csi(ch); }
        else if (seq_.size() < 256) seq_ += ch;
    }
}

void TerminalScreen::put(uint32_t cp) {
    if (lineDrawing_[charset_] && cp >= 0x60 && cp <= 0x7E) cp = kLineDrawing[cp - 0x60];
    const int width = charWidth(cp);
    if (width == 0) return;
    if (autoWrap_ && (pendingWrap_ || (width == 2 && x_ == cols_ - 1))) { row(y_).wrapped = true; x_ = 0; lineFeed(); }
    pendingWrap_ = false;
    if (x_ + width > cols_) return;
    auto& cells = row(y_).cells;
    const size_t at = static_cast<size_t>(x_);
    if (insert_) { cells.insert(cells.begin() + x_, static_cast<size_t>(width), blank()); cells.resize(static_cast<size_t>(cols_)); }
    if (cells[at].width == 0 && at > 0) cells[at - 1] = blank();
    const size_t next = at + static_cast<size_t>(width);
    if (next < cells.size() && cells[next].width == 0) cells[next] = blank();
    cells[at] = {cp, fg_, bg_, attrs_, static_cast<uint8_t>(width)};
    if (width == 2) cells[at + 1] = {' ', fg_, bg_, attrs_, 0};
    last_ = cp;
    x_ += width;
    if (x_ >= cols_) { x_ = cols_ - 1; pendingWrap_ = autoWrap_; }
}

void TerminalScreen::control(unsigned char c) {
    switch (c) {
        case 0x08: if (x_ > 0) --x_; pendingWrap_ = false; break;
        case 0x09: { int next = x_ + 1; while (next < cols_ - 1 && !tabs_[static_cast<size_t>(next)]) ++next; x_ = std::min(next, cols_ - 1); pendingWrap_ = false; break; }
        case 0x0A: case 0x0B: case 0x0C: if (newLineMode_) x_ = 0; lineFeed(); pendingWrap_ = false; break;
        case 0x0D: x_ = 0; pendingWrap_ = false; break;
        case 0x0E: charset_ = 1; break;
        case 0x0F: charset_ = 0; break;
        case 0x18: case 0x1A: state_ = State::Text; break;
        case 0x1B: seq_.clear(); state_ = State::Escape; break;
        default: break;
    }
}

void TerminalScreen::escape(unsigned char c) {
    state_ = State::Text;
    switch (c) {
        case '[': seq_.clear(); state_ = State::Csi; break;
        case ']': case 'P': case 'X': case '^': case '_': seq_.clear(); stringKind_ = static_cast<char>(c); state_ = State::String; break;
        case '(': case ')': case '*': case '+': charsetSlot_ = c - '('; state_ = State::Charset; break;
        case ' ': case '#': case '%': state_ = State::EscapeSkip; break;
        case '7': saveCursor(); break;
        case '8': restoreCursor(); break;
        case 'D': lineFeed(); pendingWrap_ = false; break;
        case 'E': x_ = 0; lineFeed(); pendingWrap_ = false; break;
        case 'M': reverseLineFeed(); pendingWrap_ = false; break;
        case 'H': tabs_[static_cast<size_t>(x_)] = true; break;
        case 'c': reset(); break;
        default: break;
    }
}

void TerminalScreen::lineFeed() {
    if (y_ == bottom_) scroll(1);
    else if (y_ < rows_ - 1) ++y_;
}

void TerminalScreen::reverseLineFeed() {
    if (y_ == top_) scroll(-1);
    else if (y_ > 0) --y_;
}

void TerminalScreen::scroll(int n) {
    const int height = bottom_ - top_ + 1;
    const int count = std::min(std::abs(n), height);
    const auto first = screen_.begin() + top_, last = screen_.begin() + bottom_ + 1;
    Line empty;
    if (bg_) empty.cells.assign(static_cast<size_t>(cols_), blank());
    if (n > 0) {
        if (top_ == 0 && !alt_) for (int i = 0; i < count; ++i) pushHistory(std::move(screen_[static_cast<size_t>(i)]));
        std::rotate(first, first + count, last);
        std::fill(last - count, last, empty);
    } else {
        std::rotate(first, last - count, last);
        std::fill(first, first + count, empty);
    }
}

void TerminalScreen::moveTo(int x, int y) {
    const int from = origin_ ? top_ : 0, to = origin_ ? bottom_ : rows_ - 1;
    x_ = std::clamp(x, 0, cols_ - 1);
    y_ = std::clamp(y + from, from, to);
    pendingWrap_ = false;
}

void TerminalScreen::eraseCells(int y, int from, int to) {
    Line& l = row(y);
    from = std::max(0, from);
    if (to >= cols_) { l.wrapped = false; to = static_cast<int>(l.cells.size()); }   // also what a narrower window hides
    if (from > 0 && from < static_cast<int>(l.cells.size()) && l.cells[static_cast<size_t>(from)].width == 0) l.cells[static_cast<size_t>(from) - 1] = blank();
    if (to > 0 && to < static_cast<int>(l.cells.size()) && l.cells[static_cast<size_t>(to)].width == 0) l.cells[static_cast<size_t>(to)] = blank();
    for (int i = from; i < to; ++i) l.cells[static_cast<size_t>(i)] = blank();
}

void TerminalScreen::saveCursor() { saved_[alt_] = {x_, y_, fg_, bg_, attrs_, origin_, pendingWrap_, {lineDrawing_[0], lineDrawing_[1]}, charset_}; }

void TerminalScreen::restoreCursor() {
    const Saved& s = saved_[alt_];
    x_ = std::min(s.x, cols_ - 1); y_ = std::min(s.y, rows_ - 1);
    fg_ = s.fg; bg_ = s.bg; attrs_ = s.attrs; origin_ = s.origin; pendingWrap_ = s.wrap && x_ == cols_ - 1;
    lineDrawing_[0] = s.lines[0]; lineDrawing_[1] = s.lines[1]; charset_ = s.charset;
}

void TerminalScreen::setAlt(bool on, bool keepCursor) {
    if (on == alt_) return;
    if (on) {
        if (keepCursor) saveCursor();
        other_ = std::move(screen_);
        otherX_ = x_; otherY_ = y_;
        screen_.assign(static_cast<size_t>(rows_), Line{});
        alt_ = true;
    } else {
        screen_ = std::move(other_);
        other_.clear();
        screen_.resize(static_cast<size_t>(rows_));
        alt_ = false;
        x_ = otherX_; y_ = otherY_;
        if (keepCursor) restoreCursor();
    }
    top_ = 0; bottom_ = rows_ - 1; pendingWrap_ = false;
}

void TerminalScreen::mode(int number, bool on, bool isPrivate) {
    if (!isPrivate) {
        if (number == 4) insert_ = on;
        else if (number == 20) newLineMode_ = on;
        return;
    }
    switch (number) {
        case 1: appCursor_ = on; break;
        case 6: origin_ = on; moveTo(0, 0); break;
        case 7: autoWrap_ = on; pendingWrap_ = pendingWrap_ && on; break;
        case 25: cursorVisible_ = on; break;
        case 47: case 1047: setAlt(on, false); break;
        case 1048: if (on) saveCursor(); else restoreCursor(); break;
        case 1049: setAlt(on, true); break;
        case 1000: case 1002: case 1003: mouseMode_ = on ? number : 0; break;
        case 1004: focusEvents_ = on; break;
        case 1006: sgrMouse_ = on; break;
        case 2004: bracketedPaste_ = on; break;
        default: break;
    }
}

void TerminalScreen::csi(char final) {
    char marker = 0, middle = 0;
    std::vector<Param> p;
    Param now;
    for (const char ch : seq_) {
        if (ch >= '<' && ch <= '?') { if (!marker) marker = ch; }
        else if (ch >= '0' && ch <= '9') now.value = std::min((now.value < 0 ? 0 : now.value) * 10 + (ch - '0'), 99999);
        else if (ch == ';' || ch == ':') { p.push_back(now); now = {}; now.sub = ch == ':'; }
        else if (ch >= 0x20 && ch < 0x30) middle = ch;
    }
    p.push_back(now);
    auto arg = [&](size_t i, int fallback) { return i < p.size() && p[i].value > 0 ? p[i].value : fallback; };
    auto raw = [&](size_t i) { return i < p.size() && p[i].value > 0 ? p[i].value : 0; };
    if (middle) {
        if (middle == ' ' && final == 'q') cursorStyle_ = raw(0);
        else if (middle == '!' && final == 'p') { insert_ = origin_ = appCursor_ = pendingWrap_ = false; autoWrap_ = cursorVisible_ = true; top_ = 0; bottom_ = rows_ - 1; fg_ = bg_ = 0; attrs_ = 0; }
        else if (middle == '$' && final == 'p') replies_ += "\x1b[" + std::string(marker ? 1 : 0, '?') + std::to_string(raw(0)) + ";0$y";
        return;
    }
    if (marker == '?') {
        if (final == 'h' || final == 'l') for (auto& param : p) mode(param.value, final == 'h', true);
        else if (final == 'J' || final == 'K') marker = 0;
        else if (final == 'n' && raw(0) == 6) replies_ += "\x1b[?" + std::to_string(y_ + 1) + ";" + std::to_string(x_ + 1) + "R";
        if (marker) return;
    }
    if (marker == '>' && final == 'c') { replies_ += "\x1b[>0;10;1c"; return; }
    if (marker) return;
    auto cells = [&]() -> std::vector<Cell>& { return row(y_).cells; };
    switch (final) {
        case '@': {
            const int n = std::min(arg(0, 1), cols_ - x_);
            auto& c = cells();
            c.insert(c.begin() + x_, static_cast<size_t>(n), blank());
            c.resize(static_cast<size_t>(cols_));
            pendingWrap_ = false;
            break;
        }
        case 'P': {
            const int n = std::min(arg(0, 1), cols_ - x_);
            auto& c = cells();
            c.resize(static_cast<size_t>(cols_));
            c.erase(c.begin() + x_, c.begin() + x_ + n);
            c.resize(static_cast<size_t>(cols_), blank());
            pendingWrap_ = false;
            break;
        }
        case 'X': eraseCells(y_, x_, std::min(cols_, x_ + arg(0, 1))); pendingWrap_ = false; break;
        case 'A': y_ = std::max(y_ >= top_ ? top_ : 0, y_ - arg(0, 1)); pendingWrap_ = false; break;
        case 'B': case 'e': y_ = std::min(y_ <= bottom_ ? bottom_ : rows_ - 1, y_ + arg(0, 1)); pendingWrap_ = false; break;
        case 'C': case 'a': x_ = std::min(cols_ - 1, x_ + arg(0, 1)); pendingWrap_ = false; break;
        case 'D': x_ = std::max(0, x_ - arg(0, 1)); pendingWrap_ = false; break;
        case 'E': x_ = 0; y_ = std::min(y_ <= bottom_ ? bottom_ : rows_ - 1, y_ + arg(0, 1)); pendingWrap_ = false; break;
        case 'F': x_ = 0; y_ = std::max(y_ >= top_ ? top_ : 0, y_ - arg(0, 1)); pendingWrap_ = false; break;
        case 'G': case '`': x_ = std::clamp(arg(0, 1) - 1, 0, cols_ - 1); pendingWrap_ = false; break;
        case 'd': moveTo(x_, arg(0, 1) - 1); break;
        case 'H': case 'f': moveTo(arg(1, 1) - 1, arg(0, 1) - 1); break;
        case 'I': for (int i = arg(0, 1); i-- > 0;) control(0x09); break;
        case 'Z': for (int i = arg(0, 1); i-- > 0 && x_ > 0;) { --x_; while (x_ > 0 && !tabs_[static_cast<size_t>(x_)]) --x_; } pendingWrap_ = false; break;
        case 'J': {
            const int how = raw(0);
            if (how == 3) { clearHistory(); break; }
            if (how == 0) eraseCells(y_, x_, cols_);
            else if (how == 1) eraseCells(y_, 0, x_ + 1);
            for (int y = how == 0 ? y_ + 1 : 0; y < (how == 1 ? y_ : rows_); ++y) eraseCells(y, 0, cols_);
            pendingWrap_ = false;
            break;
        }
        case 'K': eraseCells(y_, raw(0) == 0 ? x_ : 0, raw(0) == 1 ? x_ + 1 : cols_); pendingWrap_ = false; break;
        case 'L': case 'M':
            if (y_ >= top_ && y_ <= bottom_) {
                const int keep = top_;
                const bool main = alt_;
                top_ = y_; alt_ = true;   // lines taken out in the middle of the screen don't go to the history
                scroll(final == 'M' ? arg(0, 1) : -arg(0, 1));
                top_ = keep; alt_ = main;
                x_ = 0; pendingWrap_ = false;
            }
            break;
        case 'S': scroll(arg(0, 1)); break;
        case 'T': if (p.size() < 2) scroll(-arg(0, 1)); break;
        case 'b': for (int i = std::min(arg(0, 1), cols_ * rows_); i-- > 0;) put(last_); break;
        case 'g': if (raw(0) == 3) tabs_.assign(tabs_.size(), false); else tabs_[static_cast<size_t>(x_)] = false; break;
        case 'h': case 'l': for (auto& param : p) mode(param.value, final == 'h', false); break;
        case 'm': sgr(p); break;
        case 'n':
            if (raw(0) == 5) replies_ += "\x1b[0n";
            else if (raw(0) == 6) replies_ += "\x1b[" + std::to_string(y_ - (origin_ ? top_ : 0) + 1) + ";" + std::to_string(x_ + 1) + "R";
            break;
        case 'c': replies_ += "\x1b[?62;22c"; break;
        case 'r': {
            const int from = arg(0, 1) - 1, to = std::min(arg(1, rows_), rows_) - 1;
            if (from < to) { top_ = from; bottom_ = to; moveTo(0, 0); }
            break;
        }
        case 's': saveCursor(); break;
        case 'u': restoreCursor(); break;
        case 't': if (raw(0) == 18) replies_ += "\x1b[8;" + std::to_string(rows_) + ";" + std::to_string(cols_) + "t"; break;
        default: break;
    }
}

void TerminalScreen::sgr(const std::vector<Param>& p) {
    for (size_t i = 0; i < p.size(); ++i) {
        const int n = std::max(0, p[i].value);
        size_t subs = 0;
        while (i + subs + 1 < p.size() && p[i + subs + 1].sub) ++subs;
        auto at = [&](size_t k) { return k < p.size() ? static_cast<uint32_t>(std::clamp(p[k].value, 0, 255)) : 0u; };
        if (n == 38 || n == 48 || n == 58) {
            uint32_t color = 0;
            bool known = false;
            const uint32_t kind = at(i + 1);
            if (subs) {
                if (kind == 5) { color = kPalette | at(i + 2); known = true; }
                else if (kind == 2) { const size_t c = i + (subs >= 5 ? 3 : 2); color = kRgb | at(c) << 16 | at(c + 1) << 8 | at(c + 2); known = true; }
                i += subs;
            } else if (kind == 5) { color = kPalette | at(i + 2); known = true; i += 2; }
            else if (kind == 2) { color = kRgb | at(i + 2) << 16 | at(i + 3) << 8 | at(i + 4); known = true; i += 4; }
            if (known && n == 38) fg_ = color;
            if (known && n == 48) bg_ = color;
            continue;
        }
        if (n == 0) { fg_ = bg_ = 0; attrs_ = 0; }
        else if (n == 1) attrs_ |= Bold;
        else if (n == 2) attrs_ |= Dim;
        else if (n == 3) attrs_ |= Italic;
        else if (n == 4) { if (subs && at(i + 1) == 0) attrs_ &= ~Underline; else attrs_ |= Underline; }
        else if (n == 7) attrs_ |= Inverse;
        else if (n == 8) attrs_ |= Hidden;
        else if (n == 9) attrs_ |= Strike;
        else if (n == 21) attrs_ |= Underline;
        else if (n == 22) attrs_ &= ~(Bold | Dim);
        else if (n == 23) attrs_ &= ~Italic;
        else if (n == 24) attrs_ &= ~Underline;
        else if (n == 27) attrs_ &= ~Inverse;
        else if (n == 28) attrs_ &= ~Hidden;
        else if (n == 29) attrs_ &= ~Strike;
        else if (n >= 30 && n <= 37) fg_ = kPalette | static_cast<uint32_t>(n - 30);
        else if (n == 39) fg_ = 0;
        else if (n >= 40 && n <= 47) bg_ = kPalette | static_cast<uint32_t>(n - 40);
        else if (n == 49) bg_ = 0;
        else if (n >= 90 && n <= 97) fg_ = kPalette | static_cast<uint32_t>(n - 90 + 8);
        else if (n >= 100 && n <= 107) bg_ = kPalette | static_cast<uint32_t>(n - 100 + 8);
        i += subs;
    }
}

void TerminalScreen::osc() {
    std::string s;
    s.swap(seq_);
    if (stringKind_ != ']') return;
    const size_t semi = s.find(';');
    if (semi == std::string::npos) return;
    const std::string what = s.substr(0, semi), value = s.substr(semi + 1);
    if (what == "0" || what == "2") title_ = value.substr(0, 512);
    else if ((what == "10" || what == "11") && value == "?") {
        const uint32_t c = what == "10" ? answerFg_ : answerBg_;
        char answer[64];
        std::snprintf(answer, sizeof(answer), "\x1b]%s;rgb:%02x%02x/%02x%02x/%02x%02x\x1b\\", what.c_str(), c >> 16 & 255, c >> 16 & 255, c >> 8 & 255, c >> 8 & 255, c & 255, c & 255);
        replies_ += answer;
    }
}

// ── reading ──

std::string TerminalScreen::text(Point from, Point to) const {
    std::string out;
    for (long long n = std::max(from.line, firstLine()); n <= to.line && n < endLine(); ++n) {
        const Line& l = line(n);
        const size_t begin = n == from.line ? static_cast<size_t>(std::max(0, from.col)) : 0;
        size_t end = n == to.line ? std::min(l.cells.size(), static_cast<size_t>(std::max(0, to.col))) : l.cells.size();
        if (!l.wrapped) while (end > begin && l.cells[end - 1].cp == ' ' && l.cells[end - 1].width == 1) --end;
        for (size_t i = begin; i < end; ++i) if (l.cells[i].width) appendUtf8(out, l.cells[i].cp);
        if (n < to.line && !l.wrapped) out += '\n';
    }
    return out;
}

void TerminalScreen::wordAt(Point at, Point& from, Point& to) const {
    const auto& cells = line(at.line).cells;
    from = to = at;
    if (at.col < 0 || at.col >= static_cast<int>(cells.size())) return;
    auto kind = [&](int i) {
        const uint32_t cp = cells[static_cast<size_t>(i)].cp;
        if (cp == ' ') return 0;
        return cp >= 0x80 || (cp >= '0' && cp <= '9') || ((cp | 32) >= 'a' && (cp | 32) <= 'z') || std::string_view("_-./\\:~@%+#?&=").find(static_cast<char>(cp)) != std::string_view::npos ? 1 : 2;
    };
    const int wanted = kind(at.col);
    while (from.col > 0 && kind(from.col - 1) == wanted) --from.col;
    while (to.col < static_cast<int>(cells.size()) && kind(to.col) == wanted) ++to.col;
}
