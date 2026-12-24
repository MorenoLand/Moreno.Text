#pragma once
// The panel with the terminals at the bottom of the window: a strip with a tab per shell, and below it the screen of the active one.
#include "Theme/ThemeEngine.h"
#include <SDL2/SDL.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class FontAtlas;
class TerminalScreen;

class TerminalPanel {
public:
    static constexpr int kWakeEvent = 0x4d54;   // code of the SDL user event sent when a shell printed something
    struct Look { ThemeColor back, text, caret, selection; int blinkMs = 500; };
    enum class Pointer { Arrow, Text, Resize };

    TerminalPanel();
    ~TerminalPanel();
    bool open(const std::string& dir);   // starts a shell in the folder and shows it; false if it can't be started
    void show(const std::string& dir);   // shows the shells that run, or starts one in the folder
    void hide();
    void closeAll();
    bool visible() const { return visible_ && !sessions_.empty(); }
    bool focused() const { return focused_ && visible(); }
    void setFocused(bool on);
    float height() const;                // 0 while hidden
    bool contains(float y) const { return visible() && y >= top() && y < bottom_; }
    bool dragging() const { return drag_ != Drag::None; }
    Pointer pointer() const { return pointer_; }
    void layout(FontAtlas& mono, FontAtlas& ui, float width, float bottom, float windowH);
    void draw(FontAtlas& mono, FontAtlas& bold, FontAtlas& ui, const Look& look, float windowH);
    bool update();                       // takes what the shells printed; true if there was anything
    void handleKey(const SDL_Event& e);
    bool handleMouse(const SDL_Event& e, float mouseX, float mouseY);
    size_t count() const { return sessions_.size(); }
    const TerminalScreen* screen() const;
    std::string selectedText() const;
    void write(const std::string& bytes);   // as if typed

private:
    struct Session;
    struct Tab { float x0 = 0.f, x1 = 0.f; };
    enum class Drag { None, Edge, Select, Scrollbar, Report };
    Session* current() const { return active_ < sessions_.size() ? sessions_[active_].get() : nullptr; }
    float top() const { return bottom_ - height(); }
    float gridTop() const { return top() + kStripH + 3.f; }
    float gridRight() const { return width_ - kBarW; }
    void close(size_t index);
    void select(size_t index);
    void scrollTo(long long line);
    void copySelection();
    void paste();
    bool reportMouse(int button, bool down, bool motion, float x, float y);
    void drawStrip(FontAtlas& ui, float windowH);
    bool thumb(float& y0, float& y1) const;

    static constexpr float kStripH = 26.f, kPadX = 8.f, kBarW = 10.f, kMinH = 90.f;
    std::vector<std::unique_ptr<Session>> sessions_;
    size_t active_ = 0;
    bool visible_ = false, focused_ = false;
    float height_ = 0.f, maxH_ = 600.f, width_ = 800.f, bottom_ = 600.f, cellW_ = 8.f, cellH_ = 16.f;
    int cols_ = 80, rows_ = 24;
    std::vector<Tab> tabs_;
    float plusX_ = 0.f, hideX_ = 0.f, mouseX_ = -1.f, mouseY_ = -1.f, dragOffset_ = 0.f, wheel_ = 0.f;
    Drag drag_ = Drag::None;
    int dragButton_ = 0, clicks_ = 0;
    Pointer pointer_ = Pointer::Arrow;
    uint32_t inputAt_ = 0;
};
