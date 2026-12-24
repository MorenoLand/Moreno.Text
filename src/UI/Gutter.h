#pragma once
#include <string>
#include <utility>
#include <vector>

class FontAtlas;

class Gutter {
public:
    Gutter() = default;
    void draw(FontAtlas& font, size_t totalLines, size_t currentLine,
              const std::vector<std::pair<size_t, float>>& lines, float originX, float windowH, float titlebarH);   // lines: number and top of each line on screen
    float width() const { return hidden_ ? margin_ : width_; }
    void setHidden(bool hidden, float margin) { hidden_ = hidden; margin_ = margin; }   // hidden: `margin` pixels of empty space stand in for it
    bool hidden() const { return hidden_; }
    void setNumbers(bool numbers) { numbers_ = numbers; }   // without them only fold arrows and marks remain
    void setRelative(bool relative) { relative_ = relative; }
private:
    bool relative_ = false, hidden_ = false, numbers_ = true;
    float margin_ = 0.f;
    float width_ = 48.f;
    float padding_ = 8.f;
    static int digitCount(size_t n);
};
