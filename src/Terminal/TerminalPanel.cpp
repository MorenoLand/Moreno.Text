#include "Terminal/TerminalPanel.h"
#include "Renderer/FontAtlas.h"
#include "Renderer/GLRenderer.h"
#include "Settings/SettingsManager.h"
#include "Terminal/Pty.h"
#include "Terminal/TerminalScreen.h"
#include "UI/Shapes.h"
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace fs = std::filesystem;
using Point = TerminalScreen::Point;

struct TerminalPanel::Session {
    std::unique_ptr<Pty> pty;
    TerminalScreen screen;
    std::string dir, label;
    long long top = -1;      // the first line shown, or -1 to stay at the end
    Point anchor, head;
    bool typed = false, dead = false;
    Session(int cols, int rows) : screen(cols, rows) {}
    long long shownTop() const { return top < 0 ? screen.topLine() : std::clamp(top, screen.firstLine(), screen.topLine()); }
    bool selected() const { return !(anchor == head); }
    Point from() const { return std::min(anchor, head); }
    Point to() const { return std::max(anchor, head); }
    void clearSelection() { anchor = head = {}; }
};

namespace {

ThemeColor rgb(uint32_t c) { return {static_cast<float>(c >> 16 & 255) / 255.f, static_cast<float>(c >> 8 & 255) / 255.f, static_cast<float>(c & 255) / 255.f, 1.f}; }
uint32_t packed(const ThemeColor& c) { return static_cast<uint32_t>(c.r * 255.f + 0.5f) << 16 | static_cast<uint32_t>(c.g * 255.f + 0.5f) << 8 | static_cast<uint32_t>(c.b * 255.f + 0.5f); }
ThemeColor mix(const ThemeColor& a, const ThemeColor& b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, 1.f}; }

float luminance(const ThemeColor& c) {
    auto linear = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
    return 0.2126f * linear(c.r) + 0.7152f * linear(c.g) + 0.0722f * linear(c.b);
}

ThemeColor paletteColor(uint32_t n, bool light, bool background) {
    static const uint32_t dark[16] = {0x16191D, 0xE06C75, 0x98C379, 0xE5C07B, 0x61AFEF, 0xC678DD, 0x56B6C2, 0xC8CCD4, 0x6B7280, 0xFF7B86, 0xB5E08F, 0xF5D88F, 0x7CC3FF, 0xDA93F0, 0x6FD3E0, 0xFFFFFF};
    static const uint32_t bright[16] = {0x24292E, 0xC4342B, 0x2E7D32, 0x9A6700, 0x0A5CC5, 0x8A3FB5, 0x11747F, 0x6E7781, 0x57606A, 0xD64C43, 0x3B9440, 0xB07A00, 0x2F7DE1, 0xA35BCF, 0x1B8F9C, 0x8C959F};
    if (n < 16) return background && light && (n == 7 || n == 15) ? rgb(n == 7 ? 0xDDE1E6 : 0xFFFFFF) : rgb((light ? bright : dark)[n]);
    if (n >= 232) return rgb((8 + (n - 232) * 10) * 0x010101);
    auto level = [](uint32_t v) { return v ? 55 + v * 40 : 0; };
    return rgb(level((n - 16) / 36) << 16 | level((n - 16) / 6 % 6) << 8 | level((n - 16) % 6));
}

// Text on the plain background that would be hard to see moves toward black or white.
ThemeColor readable(ThemeColor c, const ThemeColor& back) {
    const float b = luminance(back);
    const ThemeColor away = b < 0.3f ? ThemeColor{1.f, 1.f, 1.f, 1.f} : ThemeColor{0.f, 0.f, 0.f, 1.f};
    for (int i = 0; i < 8; ++i) {
        const float l = luminance(c);
        if ((std::max(l, b) + 0.05f) / (std::min(l, b) + 0.05f) >= 2.6f) break;
        c = mix(c, away, 0.18f);
    }
    return c;
}

// Weights of the lines from the middle of a cell up, right, down and left: 1 thin, 2 heavy, 3 double.
int boxLines(uint32_t cp) {
    switch (cp) {
        case 0x2500: return 0x0101; case 0x2501: return 0x0202; case 0x2502: return 0x1010; case 0x2503: return 0x2020;
        case 0x250C: return 0x0110; case 0x250F: return 0x0220; case 0x2510: return 0x0011; case 0x2513: return 0x0022;
        case 0x2514: return 0x1100; case 0x2517: return 0x2200; case 0x2518: return 0x1001; case 0x251B: return 0x2002;
        case 0x251C: return 0x1110; case 0x2523: return 0x2220; case 0x2524: return 0x1011; case 0x252B: return 0x2022;
        case 0x252C: return 0x0111; case 0x2533: return 0x0222; case 0x2534: return 0x1101; case 0x253B: return 0x2202;
        case 0x253C: return 0x1111; case 0x254B: return 0x2222; case 0x2550: return 0x0303; case 0x2551: return 0x3030;
        case 0x2554: return 0x0330; case 0x2557: return 0x0033; case 0x255A: return 0x3300; case 0x255D: return 0x3003;
        case 0x2560: return 0x3330; case 0x2563: return 0x3033; case 0x2566: return 0x0333; case 0x2569: return 0x3303;
        case 0x256C: return 0x3333; default: return 0;
    }
}

// Lines and blocks are drawn as shapes that fill the whole cell, so they join without gaps. False for any other character.
bool drawShape(std::vector<float>& v, uint32_t cp, float x0, float y0, float w, float h, const ThemeColor& c) {
    if (cp < 0x2500 || cp > 0x259F) return false;
    const float x1 = x0 + w, y1 = y0 + h, cx = std::floor(x0 + w * 0.5f), cy = std::floor(y0 + h * 0.5f);
    if (cp >= 0x256D && cp <= 0x2570) {   // rounded corners
        const bool right = cp == 0x256D || cp == 0x2570, down = cp <= 0x256E;
        const float mx = cx + 0.5f, my = cy + 0.5f, ex = right ? x1 : x0, radius = std::min(std::abs(ex - mx), h * 0.4f), sx = right ? 1.f : -1.f, sy = down ? 1.f : -1.f;
        Shapes::Point last{ex, my};
        for (int i = 0; i <= 6; ++i) {
            const float t = Shapes::Pi * 0.5f * static_cast<float>(i) / 6.f;
            const Shapes::Point next{mx + sx * (radius - radius * std::sin(t)), my + sy * (radius - radius * std::cos(t))};
            Shapes::line(v, last, next, 1.f, c);
            last = next;
        }
        Shapes::rect(v, cx, down ? my + radius : y0, cx + 1.f, down ? y1 : my - radius, c);
        return true;
    }
    if (cp >= 0x2580) {
        if (cp == 0x2580) Shapes::rect(v, x0, y0, x1, y0 + h * 0.5f, c);
        else if (cp <= 0x2588) Shapes::rect(v, x0, y1 - h * static_cast<float>(cp - 0x2580) / 8.f, x1, y1, c);
        else if (cp <= 0x258F) Shapes::rect(v, x0, y0, x0 + w * static_cast<float>(0x2590 - cp) / 8.f, y1, c);
        else if (cp == 0x2590) Shapes::rect(v, x0 + w * 0.5f, y0, x1, y1, c);
        else if (cp <= 0x2593) Shapes::rect(v, x0, y0, x1, y1, c, 0.25f * static_cast<float>(cp - 0x2590));
        else if (cp == 0x2594) Shapes::rect(v, x0, y0, x1, y0 + h / 8.f, c);
        else if (cp == 0x2595) Shapes::rect(v, x1 - w / 8.f, y0, x1, y1, c);
        else {   // the quarters: upper left, upper right, lower left, lower right
            static const int quarters[] = {4, 8, 1, 13, 9, 7, 11, 2, 6, 14};
            const int q = quarters[cp - 0x2596];
            const float mx = x0 + w * 0.5f, my = y0 + h * 0.5f;
            if (q & 1) Shapes::rect(v, x0, y0, mx, my, c);
            if (q & 2) Shapes::rect(v, mx, y0, x1, my, c);
            if (q & 4) Shapes::rect(v, x0, my, mx, y1, c);
            if (q & 8) Shapes::rect(v, mx, my, x1, y1, c);
        }
        return true;
    }
    const int lines = boxLines(cp);
    if (!lines) return false;
    const int up = lines >> 12, right = lines >> 8 & 15, down = lines >> 4 & 15, left = lines & 15;
    if (up == 3 || right == 3 || down == 3 || left == 3) {
        const float d = 1.f;   // the two lines are one pixel away from the middle, on both sides
        auto across = [&](float y, float a, float b) { Shapes::rect(v, a, y, b, y + 1.f, c); };
        auto along = [&](float x, float a, float b) { Shapes::rect(v, x, a, x + 1.f, b, c); };
        if (right) { across(cy - d, up ? cx + d : cx - d, x1); across(cy + d, down ? cx + d : cx - d, x1); }
        if (left) { across(cy - d, x0, up ? cx - d + 1.f : cx + d + 1.f); across(cy + d, x0, down ? cx - d + 1.f : cx + d + 1.f); }
        if (down) { along(cx - d, left ? cy + d : cy - d, y1); along(cx + d, right ? cy + d : cy - d, y1); }
        if (up) { along(cx - d, y0, left ? cy - d + 1.f : cy + d + 1.f); along(cx + d, y0, right ? cy - d + 1.f : cy + d + 1.f); }
        return true;
    }
    auto size = [](int weight) { return weight == 2 ? 3.f : 1.f; };
    auto before = [](int weight) { return weight == 2 ? 1.f : 0.f; };
    const int wide = std::max(up, down), high = std::max(left, right);
    if (up) Shapes::rect(v, cx - before(up), y0, cx - before(up) + size(up), cy + (high ? size(high) - before(high) : 0.f), c);
    if (down) Shapes::rect(v, cx - before(down), up ? cy + (high ? size(high) - before(high) : 0.f) : cy - before(high), cx - before(down) + size(down), y1, c);
    if (left) Shapes::rect(v, x0, cy - before(left), cx - (wide ? before(wide) : 0.f), cy - before(left) + size(left), c);
    if (right) Shapes::rect(v, wide ? cx + size(wide) - before(wide) : cx, cy - before(right), x1, cy - before(right) + size(right), c);
    return true;
}

// The bytes a terminal sends for a key without text of its own; empty for the others.
std::string keyBytes(SDL_Keycode sym, Uint16 mod, bool appCursor) {
    const bool shift = (mod & KMOD_SHIFT) != 0, ctrl = (mod & KMOD_CTRL) != 0, alt = (mod & KMOD_ALT) != 0;
    const int modifiers = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    auto letter = [&](char c, bool ss3) { return modifiers > 1 ? "\x1b[1;" + std::to_string(modifiers) + c : std::string(ss3 ? "\x1bO" : "\x1b[") + c; };
    auto number = [&](int n) { return "\x1b[" + std::to_string(n) + (modifiers > 1 ? ";" + std::to_string(modifiers) : std::string()) + "~"; };
    const std::string escape = alt ? "\x1b" : "";
    switch (sym) {
        case SDLK_UP: return letter('A', appCursor);
        case SDLK_DOWN: return letter('B', appCursor);
        case SDLK_RIGHT: return letter('C', appCursor);
        case SDLK_LEFT: return letter('D', appCursor);
        case SDLK_HOME: return letter('H', appCursor);
        case SDLK_END: return letter('F', appCursor);
        case SDLK_INSERT: return number(2);
        case SDLK_DELETE: return number(3);
        case SDLK_PAGEUP: return number(5);
        case SDLK_PAGEDOWN: return number(6);
        case SDLK_F1: case SDLK_F2: case SDLK_F3: case SDLK_F4: return letter(static_cast<char>('P' + (sym - SDLK_F1)), true);
        case SDLK_F5: return number(15);
        case SDLK_F6: case SDLK_F7: case SDLK_F8: case SDLK_F9: case SDLK_F10: return number(17 + (sym - SDLK_F6));
        case SDLK_F11: case SDLK_F12: return number(23 + (sym - SDLK_F11));
        case SDLK_RETURN: case SDLK_KP_ENTER: return escape + (ctrl ? "\n" : "\r");
        case SDLK_BACKSPACE: return escape + (ctrl ? "\x08" : "\x7f");
        case SDLK_TAB: return shift ? "\x1b[Z" : escape + "\t";
        case SDLK_ESCAPE: return "\x1b";
        default: break;
    }
    if (sym < 0x20 || sym > 0x7E) return {};
    if (ctrl && !(mod & (KMOD_RALT | KMOD_MODE))) {   // with the right Alt it is a character of the layout, which comes as text
        if (sym >= 'a' && sym <= 'z') return escape + static_cast<char>(sym - 'a' + 1);
        if (sym >= '[' && sym <= '_') return escape + static_cast<char>(sym - '@');
        if (sym == ' ' || sym == '2') return escape + std::string(1, '\0');
        if (sym == '6') return escape + "\x1e";
        if (sym == '-' || sym == '/') return escape + "\x1f";
        return {};
    }
#ifndef __APPLE__
    if (alt && !ctrl && !(mod & (KMOD_RALT | KMOD_MODE)) && ((sym >= 'a' && sym <= 'z') || !shift)) return escape + static_cast<char>(shift ? sym - 32 : sym);
#endif
    return {};
}

}  // namespace

TerminalPanel::TerminalPanel() = default;
TerminalPanel::~TerminalPanel() = default;

const TerminalScreen* TerminalPanel::screen() const { return current() ? &current()->screen : nullptr; }

float TerminalPanel::height() const { return visible() ? std::clamp(height_ > 0.f ? height_ : 240.f, std::min(kMinH, maxH_), maxH_) : 0.f; }

// ── the shells ──

bool TerminalPanel::open(const std::string& dir) {
    std::string shell = SettingsManager::instance().get<std::string>("terminal_shell", "");
    if (shell.empty()) shell = Pty::defaultShell();
    auto session = std::make_unique<Session>(cols_, rows_);
    session->pty = Pty::start(shell, dir, cols_, rows_, [] {
        SDL_Event e{};
        e.type = SDL_USEREVENT;
        e.user.code = kWakeEvent;
        SDL_PushEvent(&e);
    });
    if (!session->pty) return false;
    session->dir = dir;
    fs::path folder(dir);
    if (!folder.has_filename()) folder = folder.parent_path();
    std::string name = folder.has_filename() ? folder.filename().string() : dir;
    if (name.empty()) name = "Terminal";
    auto taken = [&](const std::string& label) { return std::any_of(sessions_.begin(), sessions_.end(), [&](const auto& s) { return s->label == label; }); };
    session->label = name;
    for (int n = 2; taken(session->label); ++n) session->label = name + " " + std::to_string(n);
    sessions_.push_back(std::move(session));
    visible_ = true;
    active_ = sessions_.size() - 1;
    focused_ = false;
    setFocused(true);
    return true;
}

void TerminalPanel::show(const std::string& dir) {
    if (sessions_.empty()) { open(dir); return; }
    visible_ = true;
    setFocused(true);
}

void TerminalPanel::hide() { setFocused(false); visible_ = false; drag_ = Drag::None; }

void TerminalPanel::closeAll() { hide(); sessions_.clear(); active_ = 0; }

void TerminalPanel::close(size_t index) {
    if (index >= sessions_.size()) return;
    const bool wasFocused = focused();
    if (index == active_) drag_ = Drag::None;
    sessions_.erase(sessions_.begin() + static_cast<std::ptrdiff_t>(index));
    if (active_ > index || (active_ == index && active_ >= sessions_.size())) active_ = active_ ? active_ - 1 : 0;
    if (sessions_.empty()) { hide(); return; }
    focused_ = false;
    setFocused(wasFocused);
}

void TerminalPanel::select(size_t index) {
    if (index >= sessions_.size()) return;
    setFocused(false);
    active_ = index;
    setFocused(true);
}

void TerminalPanel::setFocused(bool on) {
    on = on && visible();
    if (on == focused_) return;
    focused_ = on;
    inputAt_ = SDL_GetTicks();
    if (Session* s = current(); s && s->screen.focusEvents()) s->pty->write(on ? "\x1b[I" : "\x1b[O");
}

void TerminalPanel::write(const std::string& bytes) {
    Session* s = current();
    if (!s || bytes.empty()) return;
    if (s->dead) { close(active_); return; }
    s->typed = true;
    s->top = -1;
    s->clearSelection();
    s->pty->write(bytes);
    inputAt_ = SDL_GetTicks();
}

bool TerminalPanel::update() {
    bool changed = false;
    for (size_t i = 0; i < sessions_.size();) {
        Session& s = *sessions_[i];
        const std::string bytes = s.pty->take();
        if (!bytes.empty()) {
            changed = true;
            s.screen.feed(bytes);
            const std::string answer = s.screen.takeReplies();
            if (!answer.empty()) s.pty->write(answer);
        }
        if (!s.dead && s.pty->ended()) {
            changed = true;
            if (s.typed || s.pty->exitCode() == 0) { close(i); continue; }
            s.dead = true;   // it failed before anything was typed, so its message stays until a key is pressed
            s.screen.feed("\r\n\x1b[0;2mThe shell ended with code " + std::to_string(s.pty->exitCode()) + ". Press a key to close it.\x1b[0m");
        }
        ++i;
    }
    return changed;
}

// ── layout and drawing ──

void TerminalPanel::layout(FontAtlas& mono, FontAtlas& ui, float width, float bottom, float windowH) {
    if (height_ <= 0.f) height_ = static_cast<float>(SettingsManager::instance().get<int>("terminal_height", 240));
    width_ = width; bottom_ = bottom; maxH_ = std::max(60.f, windowH * 0.75f);
    cellW_ = std::max(1.f, static_cast<float>(mono.getGlyph(' ').advance));
    cellH_ = std::max(1.f, mono.lineHeight());
    const float shown = visible() ? height() : std::clamp(height_, std::min(kMinH, maxH_), maxH_);
    cols_ = std::clamp(static_cast<int>((width_ - kPadX - kBarW) / cellW_), 10, 1000);
    rows_ = std::clamp(static_cast<int>((shown - kStripH - 5.f) / cellH_), 2, 500);
    if (!visible()) return;
    for (auto& s : sessions_) {
        if (s->screen.cols() == cols_ && s->screen.rows() == rows_) continue;
        if (s->screen.cols() != cols_) s->clearSelection();
        s->screen.resize(cols_, rows_);
        s->pty->resize(cols_, rows_);
    }
    tabs_.clear();
    std::vector<float> widths;
    float total = 0.f;
    for (auto& s : sessions_) { widths.push_back(std::min(220.f, ui.measureText(s->label) + 38.f)); total += widths.back(); }
    const float room = std::max(60.f, width_ - 6.f - 64.f), scale = total > room ? room / total : 1.f;
    float x = 6.f;
    for (float w : widths) { tabs_.push_back({x, x + w * scale - 2.f}); x += w * scale; }
    plusX_ = x + 2.f;
    hideX_ = width_ - 28.f;
}

bool TerminalPanel::thumb(float& y0, float& y1) const {
    const Session* s = current();
    if (!s) return false;
    const auto& screen = s->screen;
    const float total = static_cast<float>(screen.endLine() - screen.firstLine()), track = bottom_ - gridTop();
    if (screen.topLine() == screen.firstLine() || track <= 0.f) return false;
    const float size = std::max(24.f, track * static_cast<float>(screen.rows()) / total);
    y0 = gridTop() + (track - size) * static_cast<float>(s->shownTop() - screen.firstLine()) / static_cast<float>(screen.topLine() - screen.firstLine());
    y1 = y0 + size;
    return true;
}

void TerminalPanel::drawStrip(FontAtlas& ui, float windowH) {
    const auto& theme = UiTheme::instance();
    const float y0 = top(), textY = y0 + (kStripH - ui.lineHeight()) * 0.5f, cy = y0 + kStripH * 0.5f;
    const bool over = mouseY_ >= y0 + 3.f && mouseY_ < y0 + kStripH && drag_ == Drag::None;
    std::vector<float> v;
    Shapes::rect(v, 0.f, y0, width_, y0 + kStripH, theme.tabBar);
    Shapes::rect(v, 0.f, y0, width_, y0 + 1.f, drag_ == Drag::Edge || pointer_ == Pointer::Resize ? theme.accent() : theme.edge());
    for (size_t i = 0; i < tabs_.size(); ++i) {
        const Tab& t = tabs_[i];
        const bool hot = over && mouseX_ >= t.x0 && mouseX_ < t.x1;
        if (i == active_ || hot) Shapes::roundRect(v, t.x0, y0 + 4.f, t.x1, y0 + kStripH - 3.f, 4.f, i == active_ ? theme.button() : theme.surface());
        if (i != active_ && !hot) continue;
        const bool hotCross = hot && mouseX_ >= t.x1 - 20.f;
        if (hotCross) Shapes::roundRect(v, t.x1 - 19.f, cy - 8.f, t.x1 - 3.f, cy + 8.f, 3.f, theme.buttonHot());
        Shapes::cross(v, t.x1 - 11.f, cy + 0.5f, 3.2f, hotCross ? theme.label() : theme.dim());
    }
    auto button = [&](float x) {
        const bool hot = over && mouseX_ >= x && mouseX_ < x + 22.f;
        if (hot) Shapes::roundRect(v, x, y0 + 4.f, x + 22.f, y0 + kStripH - 3.f, 4.f, theme.button());
        return hot ? theme.label() : theme.dim();
    };
    const ThemeColor plus = button(plusX_), hide = button(hideX_);
    Shapes::line(v, {plusX_ + 6.5f, cy + 0.5f}, {plusX_ + 15.5f, cy + 0.5f}, 1.3f, plus);
    Shapes::line(v, {plusX_ + 11.f, cy - 4.f}, {plusX_ + 11.f, cy + 5.f}, 1.3f, plus);
    Shapes::chevron(v, hideX_ + 11.f, cy + 0.5f, 4.f, Shapes::Direction::Down, hide);
    GLRenderer::drawSolid(v);
    glEnable(GL_SCISSOR_TEST);
    for (size_t i = 0; i < tabs_.size() && i < sessions_.size(); ++i) {
        const Tab& t = tabs_[i];
        const float right = i == active_ || (over && mouseX_ >= t.x0 && mouseX_ < t.x1) ? t.x1 - 20.f : t.x1 - 6.f;
        if (right <= t.x0 + 8.f) continue;
        GLRenderer::scissor(t.x0, windowH - (y0 + kStripH), right - t.x0, kStripH);
        const ThemeColor c = i == active_ ? theme.label() : theme.dim();
        ui.drawText(sessions_[i]->label, t.x0 + 9.f, textY, c.r, c.g, c.b, 1.f);
    }
    glDisable(GL_SCISSOR_TEST);
}

void TerminalPanel::draw(FontAtlas& mono, FontAtlas& bold, FontAtlas& ui, const Look& look, float windowH) {
    Session* session = current();
    if (!visible() || !session) return;
    TerminalScreen& screen = session->screen;
    screen.setColors(packed(look.text), packed(look.back));
    const bool light = luminance(look.back) > 0.4f;
    const float left = kPadX, y0 = gridTop();
    const long long first = session->shownTop();
    const Point from = session->from(), to = session->to();
    const bool selected = session->selected();
    std::vector<float> back, front;
    Shapes::rect(back, 0.f, top(), width_, bottom_, look.back);
    struct Run { std::string text; float x, y; ThemeColor color; uint8_t attrs; };
    std::vector<Run> runs;
    auto cellBack = [&](const TerminalScreen::Cell& cell, ThemeColor& out) {   // false for the plain background
        const uint32_t c = cell.attrs & TerminalScreen::Inverse ? cell.fg : cell.bg;
        if (!c) { out = cell.attrs & TerminalScreen::Inverse ? look.text : look.back; return (cell.attrs & TerminalScreen::Inverse) != 0; }
        out = c & TerminalScreen::kRgb ? rgb(c & 0xFFFFFF) : paletteColor(c & 255, light, true);
        return true;
    };
    auto cellText = [&](const TerminalScreen::Cell& cell, const ThemeColor& behind, bool plain) {
        const uint32_t c = cell.attrs & TerminalScreen::Inverse ? cell.bg : cell.fg;
        ThemeColor out = !c ? (cell.attrs & TerminalScreen::Inverse ? look.back : look.text) : c & TerminalScreen::kRgb ? rgb(c & 0xFFFFFF) : paletteColor(c & 255, light, false);
        if (plain && c) out = readable(out, behind);
        return cell.attrs & TerminalScreen::Dim ? mix(out, behind, 0.4f) : out;
    };
    int cursorCol = screen.cursorX();
    const long long cursorLine = screen.topLine() + screen.cursorY();
    if (const auto& cells = screen.line(cursorLine).cells; cursorCol > 0 && cursorCol < static_cast<int>(cells.size()) && cells[static_cast<size_t>(cursorCol)].width == 0) --cursorCol;
    const int style = screen.cursorStyle();
    const bool steady = !focused_ || look.blinkMs <= 0 || (style > 0 && style % 2 == 0);
    const uint32_t now = SDL_GetTicks();
    const bool caretOn = screen.cursorVisible() && !session->dead && (steady || now - inputAt_ < 600u || now / static_cast<uint32_t>(look.blinkMs) % 2u == 0u);
    for (int row = 0; row < screen.rows(); ++row) {
        const long long number = first + row;
        const auto& cells = screen.line(number).cells;
        const float y = y0 + static_cast<float>(row) * cellH_;
        const int shown = std::min(static_cast<int>(cells.size()), screen.cols());
        const int selFrom = !selected || number < from.line || number > to.line ? 0 : number == from.line ? from.col : 0;
        const int selTo = !selected || number < from.line || number > to.line ? 0 : number == to.line ? to.col : std::max(shown, 1);
        int start = 0;
        ThemeColor color = look.back;
        bool filled = false;
        auto fill = [&](int end) { if (filled && end > start) Shapes::rect(back, left + static_cast<float>(start) * cellW_, y, left + static_cast<float>(end) * cellW_, y + cellH_, color); start = end; };
        Run run;
        int runEnd = -1;
        auto flush = [&] { if (!run.text.empty()) runs.push_back(std::move(run)); run = Run{}; runEnd = -1; };
        for (int x = 0; x < shown; ++x) {
            const auto& cell = cells[static_cast<size_t>(x)];
            ThemeColor behind;
            const bool own = cellBack(cell, behind);
            if (own != filled || (own && packed(behind) != packed(color))) { fill(x); filled = own; color = behind; }
            if (cell.width == 0 || cell.attrs & TerminalScreen::Hidden) continue;
            const bool lined = (cell.attrs & (TerminalScreen::Underline | TerminalScreen::Strike)) != 0;
            if (cell.cp == ' ' && !lined) { if (runEnd == x && !run.text.empty()) { run.text += ' '; ++runEnd; } continue; }
            const bool underCaret = caretOn && focused_ && number == cursorLine && x == cursorCol && style <= 2;
            const ThemeColor ink = underCaret ? look.back : cellText(cell, behind, !own);
            const float px = left + static_cast<float>(x) * cellW_, span = cellW_ * static_cast<float>(cell.width);
            if (cell.attrs & TerminalScreen::Underline) Shapes::rect(front, px, y + mono.ascent() + 2.f, px + span, y + mono.ascent() + 3.f, ink);
            if (cell.attrs & TerminalScreen::Strike) Shapes::rect(front, px, y + std::floor(cellH_ * 0.52f), px + span, y + std::floor(cellH_ * 0.52f) + 1.f, ink);
            if (cell.cp == ' ' || drawShape(front, cell.cp, px, y, span, cellH_, ink)) { flush(); continue; }
            const uint8_t face = cell.attrs & (TerminalScreen::Bold | TerminalScreen::Italic);
            if (cell.cp > 0x7E) {   // may come from another font with its own width, so it gets its place in the grid
                flush();
                std::string text;
                TerminalScreen::appendUtf8(text, cell.cp);
                runs.push_back({std::move(text), px, y, ink, face});
                continue;
            }
            if (runEnd != x || run.attrs != face || packed(run.color) != packed(ink)) { flush(); run.x = px; run.y = y; run.color = ink; run.attrs = face; runEnd = x; }
            run.text += static_cast<char>(cell.cp);
            ++runEnd;
        }
        fill(shown);
        flush();
        if (selTo > selFrom) Shapes::rect(back, left + static_cast<float>(selFrom) * cellW_, y, left + static_cast<float>(selTo) * cellW_, y + cellH_, look.selection);
        if (caretOn && number == cursorLine) {
            const float x0 = left + static_cast<float>(cursorCol) * cellW_;
            const float span = cursorCol < shown && cells[static_cast<size_t>(cursorCol)].width == 2 ? cellW_ * 2.f : cellW_;
            if (!focused_) Shapes::frame(back, x0, y, x0 + span, y + cellH_, 1.f, look.caret);
            else if (style <= 2) Shapes::rect(back, x0, y, x0 + span, y + cellH_, look.caret);
            else if (style <= 4) Shapes::rect(front, x0, y + cellH_ - 2.f, x0 + span, y + cellH_, look.caret);
            else Shapes::rect(front, x0, y, x0 + 2.f, y + cellH_, look.caret);
        }
    }
    glEnable(GL_SCISSOR_TEST);
    GLRenderer::scissor(0.f, windowH - bottom_, width_, bottom_ - top());
    GLRenderer::drawSolid(back);
    if (!front.empty()) GLRenderer::drawSolid(front);
    for (const Run& run : runs) {
        if (run.attrs & TerminalScreen::Italic) mono.drawTextItalic(run.text, run.x, run.y, 1.f, run.color.r, run.color.g, run.color.b, 1.f);
        else (run.attrs & TerminalScreen::Bold ? bold : mono).drawText(run.text, run.x, run.y, run.color.r, run.color.g, run.color.b, 1.f);
    }
    glDisable(GL_SCISSOR_TEST);
    float t0 = 0.f, t1 = 0.f;
    if (thumb(t0, t1)) {
        std::vector<float> bar;
        const bool hot = drag_ == Drag::Scrollbar || (mouseX_ >= gridRight() && mouseY_ >= gridTop() && mouseY_ < bottom_);
        Shapes::roundRect(bar, width_ - (hot ? 9.f : 7.f), t0, width_ - 2.f, t1, 3.f, UiTheme::instance().scrollThumb());
        GLRenderer::drawSolid(bar);
    }
    drawStrip(ui, windowH);
}

// ── input ──

void TerminalPanel::scrollTo(long long line) {
    Session* s = current();
    if (!s) return;
    line = std::clamp(line, s->screen.firstLine(), s->screen.topLine());
    s->top = line >= s->screen.topLine() ? -1 : line;
}

std::string TerminalPanel::selectedText() const { return current() && current()->selected() ? current()->screen.text(current()->from(), current()->to()) : std::string(); }

void TerminalPanel::copySelection() {
    const std::string text = selectedText();
    if (text.empty()) return;
    SDL_SetClipboardText(text.c_str());
    current()->clearSelection();
}

void TerminalPanel::paste() {
    Session* s = current();
    char* clip = SDL_GetClipboardText();
    std::string text = clip ? clip : "", out;
    SDL_free(clip);
    if (!s || text.empty()) return;
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\r' || c == '\n') { out += '\r'; if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i; }
        else if (c >= 0x20 ? c != 0x7F : c == '\t') out += text[i];   // pasted text can't bring control sequences along
    }
    write(s->screen.bracketedPaste() ? "\x1b[200~" + out + "\x1b[201~" : out);
}

void TerminalPanel::handleKey(const SDL_Event& e) {
    Session* s = current();
    if (!s) return;
    if (e.type == SDL_TEXTINPUT) {
#ifndef __APPLE__
        const SDL_Keymod held = SDL_GetModState();
        if ((held & KMOD_LALT) && !(held & (KMOD_RALT | KMOD_MODE | KMOD_CTRL))) return;   // already sent as a key
#endif
        write(e.text.text);
        return;
    }
    if (e.type != SDL_KEYDOWN) return;
    SDL_Keycode sym = e.key.keysym.sym;
    const Uint16 mod = e.key.keysym.mod;
    const SDL_Scancode place = e.key.keysym.scancode;
    if (sym > 0x7E && (mod & KMOD_CTRL) && place >= SDL_SCANCODE_A && place <= SDL_SCANCODE_Z) sym = 'a' + (place - SDL_SCANCODE_A);   // Ctrl+C on a layout without Latin letters
    const bool shift = (mod & KMOD_SHIFT) != 0, ctrl = (mod & KMOD_CTRL) != 0, alt = (mod & KMOD_ALT) != 0, gui = (mod & KMOD_GUI) != 0;
    const bool copyKey = (sym == SDLK_c && ((ctrl && !alt && (shift || s->selected())) || gui)) || (sym == SDLK_INSERT && ctrl && !shift);
#ifdef _WIN32
    const bool plainPaste = ctrl && !alt;
#else
    const bool plainPaste = ctrl && shift;
#endif
    if (copyKey) { copySelection(); return; }
    if ((sym == SDLK_v && (plainPaste || gui)) || (sym == SDLK_INSERT && shift && !ctrl)) { paste(); return; }
    if (!s->screen.altScreen() && shift && !alt) {
        if (sym == SDLK_PAGEUP) { scrollTo(s->shownTop() - std::max(1, s->screen.rows() - 1)); return; }
        if (sym == SDLK_PAGEDOWN) { scrollTo(s->shownTop() + std::max(1, s->screen.rows() - 1)); return; }
        if (ctrl && sym == SDLK_HOME) { scrollTo(s->screen.firstLine()); return; }
        if (ctrl && sym == SDLK_END) { scrollTo(s->screen.topLine()); return; }
    }
    if (gui) return;
    write(keyBytes(sym, mod, s->screen.appCursorKeys()));
}

// Sends the mouse to a program that asked for it.
bool TerminalPanel::reportMouse(int button, bool down, bool motion, float x, float y) {
    Session* s = current();
    if (!s || s->dead || !s->screen.mouseMode()) return false;
    const int col = std::clamp(static_cast<int>((x - kPadX) / cellW_), 0, cols_ - 1) + 1, row = std::clamp(static_cast<int>((y - gridTop()) / cellH_), 0, rows_ - 1) + 1;
    const SDL_Keymod mod = SDL_GetModState();
    int code = button + (motion ? 32 : 0) + (mod & KMOD_ALT ? 8 : 0) + (mod & KMOD_CTRL ? 16 : 0);
    if (s->screen.sgrMouse()) s->pty->write("\x1b[<" + std::to_string(code) + ";" + std::to_string(col) + ";" + std::to_string(row) + (down ? "M" : "m"));
    else if (col < 223 && row < 223) {
        if (!down) code |= 3;
        s->pty->write(std::string("\x1b[M") + static_cast<char>(32 + code) + static_cast<char>(32 + col) + static_cast<char>(32 + row));
    }
    return true;
}

bool TerminalPanel::handleMouse(const SDL_Event& e, float mouseX, float mouseY) {
    if (!visible()) return false;
    const bool motion = e.type == SDL_MOUSEMOTION, down = e.type == SDL_MOUSEBUTTONDOWN, up = e.type == SDL_MOUSEBUTTONUP, wheel = e.type == SDL_MOUSEWHEEL;
    if (!motion && !down && !up && !wheel) return false;
    if (motion || down || up) { mouseX = static_cast<float>(motion ? e.motion.x : e.button.x); mouseY = static_cast<float>(motion ? e.motion.y : e.button.y); }
    mouseX_ = mouseX; mouseY_ = mouseY;
    Session* s = current();
    const bool shift = (SDL_GetModState() & KMOD_SHIFT) != 0;
    const bool onEdge = std::abs(mouseY - top()) <= 3.f, inGrid = mouseY >= top() + kStripH && mouseY < bottom_ && mouseX < gridRight();
    auto pointAt = [&] {
        const int row = static_cast<int>(std::floor((mouseY - gridTop()) / cellH_));
        return Point{s->shownTop() + std::clamp(row, 0, rows_ - 1), std::clamp(static_cast<int>((mouseX - kPadX) / cellW_ + 0.5f), 0, cols_)};
    };
    if (drag_ != Drag::None) {
        if (motion) {
            if (drag_ == Drag::Edge) { const float bottom = bottom_; height_ = std::clamp(bottom - mouseY + dragOffset_, std::min(kMinH, maxH_), maxH_); }
            else if (drag_ == Drag::Report) { if (s && s->screen.mouseMode() >= 1002) reportMouse(dragButton_, true, true, mouseX, mouseY); }
            else if (drag_ == Drag::Scrollbar) {
                float y0 = 0.f, y1 = 0.f;
                if (s && thumb(y0, y1)) {
                    const float room = bottom_ - gridTop() - (y1 - y0), part = room > 0.f ? (mouseY - dragOffset_ - gridTop()) / room : 0.f;
                    scrollTo(s->screen.firstLine() + std::llround(std::clamp(part, 0.f, 1.f) * static_cast<float>(s->screen.topLine() - s->screen.firstLine())));
                }
            } else if (s) {
                if (mouseY < gridTop()) scrollTo(s->shownTop() - 1);
                else if (mouseY >= bottom_) scrollTo(s->shownTop() + 1);
                s->head = pointAt();
                if (clicks_ >= 3) { const bool back = s->head < s->anchor; s->head.col = back ? 0 : cols_; if (back && s->anchor.col == 0) s->anchor.col = cols_; else if (!back && s->anchor.col == cols_) s->anchor.col = 0; }
            }
            return true;
        }
        if (up) {
            if (drag_ == Drag::Report) { if (e.button.button == dragButton_ + 1) { reportMouse(dragButton_, false, false, mouseX, mouseY); drag_ = Drag::None; } return true; }
            if (e.button.button != SDL_BUTTON_LEFT) return true;
            if (drag_ == Drag::Edge) { SettingsManager::instance().set("terminal_height", static_cast<int>(height_)); SettingsManager::instance().save(); }
            drag_ = Drag::None;
            return true;
        }
    }
    if (motion) {
        pointer_ = onEdge ? Pointer::Resize : inGrid && !(s && s->screen.mouseMode() && !shift) ? Pointer::Text : Pointer::Arrow;
        if (!onEdge && !contains(mouseY)) return false;
        if (inGrid && s && s->screen.mouseMode() == 1003 && !shift) reportMouse(3, true, true, mouseX, mouseY);
        return true;
    }
    if (down && onEdge && e.button.button == SDL_BUTTON_LEFT) { drag_ = Drag::Edge; dragOffset_ = mouseY - top(); return true; }
    if (!contains(mouseY)) return false;
    if (wheel) {
        if (SDL_GetModState() & KMOD_CTRL) return false;   // changes the font size, like in the text
        if (!s || !inGrid) return true;
        wheel_ += e.wheel.preciseY != 0.f ? e.wheel.preciseY : static_cast<float>(e.wheel.y);
        const int notches = static_cast<int>(wheel_);
        if (!notches) { if (!s->screen.mouseMode() && !s->screen.altScreen()) { const int lines = static_cast<int>(wheel_ * 3.f); if (lines) { scrollTo(s->shownTop() - lines); wheel_ -= static_cast<float>(lines) / 3.f; } } return true; }
        wheel_ -= static_cast<float>(notches);
        if (s->screen.mouseMode() && !shift) for (int i = 0; i < std::abs(notches); ++i) reportMouse(notches > 0 ? 64 : 65, true, false, mouseX, mouseY);
        else if (s->screen.altScreen()) for (int i = 0; i < std::abs(notches) * 3; ++i) s->pty->write(keyBytes(notches > 0 ? SDLK_UP : SDLK_DOWN, 0, s->screen.appCursorKeys()));
        else scrollTo(s->shownTop() - notches * 3);
        return true;
    }
    if (!down) return true;
    setFocused(true);
    if (mouseY < top() + kStripH) {
        for (size_t i = 0; i < tabs_.size(); ++i) {
            if (mouseX < tabs_[i].x0 || mouseX >= tabs_[i].x1) continue;
            if (e.button.button == SDL_BUTTON_MIDDLE || (e.button.button == SDL_BUTTON_LEFT && mouseX >= tabs_[i].x1 - 20.f)) close(i);
            else select(i);
            return true;
        }
        if (e.button.button != SDL_BUTTON_LEFT) return true;
        if (mouseX >= plusX_ && mouseX < plusX_ + 22.f) open(s ? s->dir : std::string());
        else if (mouseX >= hideX_ && mouseX < hideX_ + 22.f) hide();
        return true;
    }
    if (!s) return true;
    float t0 = 0.f, t1 = 0.f;
    if (mouseX >= gridRight()) {
        if (e.button.button != SDL_BUTTON_LEFT || !thumb(t0, t1)) return true;
        if (mouseY < t0 || mouseY >= t1) scrollTo(s->shownTop() + (mouseY < t0 ? -rows_ : rows_));
        else { drag_ = Drag::Scrollbar; dragOffset_ = mouseY - t0; }
        return true;
    }
    if (s->screen.mouseMode() && !shift && e.button.button <= SDL_BUTTON_RIGHT) {
        dragButton_ = e.button.button - 1;
        reportMouse(dragButton_, true, false, mouseX, mouseY);
        drag_ = Drag::Report;
        return true;
    }
    if (e.button.button == SDL_BUTTON_RIGHT) { if (s->selected()) copySelection(); else paste(); return true; }
    if (e.button.button != SDL_BUTTON_LEFT) return true;
    clicks_ = e.button.clicks;
    const Point at = pointAt();
    if (shift && s->selected()) s->head = at;
    else if (clicks_ == 2) s->screen.wordAt({at.line, std::clamp(static_cast<int>((mouseX - kPadX) / cellW_), 0, cols_ - 1)}, s->anchor, s->head);
    else if (clicks_ >= 3) { s->anchor = {at.line, 0}; s->head = {at.line, cols_}; }
    else s->anchor = s->head = at;
    drag_ = Drag::Select;
    return true;
}
