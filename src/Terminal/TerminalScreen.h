#pragma once
// The screen of a terminal: takes the bytes a program prints and keeps the grid of characters they draw,
// together with the lines that scrolled off the top.
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <vector>

class TerminalScreen {
public:
    enum Attr : uint8_t { Bold = 1, Dim = 2, Italic = 4, Underline = 8, Inverse = 16, Hidden = 32, Strike = 64 };
    // A color is 0 for the default one, kPalette | n for one of the 256, or kRgb | 0xRRGGBB.
    static constexpr uint32_t kPalette = 1u << 24, kRgb = 2u << 24;
    struct Cell { uint32_t cp = ' ', fg = 0, bg = 0; uint8_t attrs = 0, width = 1; };   // width 0 is the right half of a wide character
    struct Line { std::vector<Cell> cells; bool wrapped = false; };                    // wrapped: the text goes on in the next line
    struct Point { long long line = 0; int col = 0; bool operator<(const Point& o) const { return line != o.line ? line < o.line : col < o.col; } bool operator==(const Point& o) const { return line == o.line && col == o.col; } };

    TerminalScreen(int cols = 80, int rows = 24, size_t historyLimit = 10000);
    void feed(std::string_view bytes);
    void resize(int cols, int rows);
    void clearHistory();
    int cols() const { return cols_; }
    int rows() const { return rows_; }
    // Lines keep their number for as long as they exist, also when older ones are dropped.
    long long firstLine() const { return alt_ ? topLine() : dropped_; }
    long long topLine() const { return dropped_ + static_cast<long long>(history_.size()); }   // the line in the first row of the screen
    long long endLine() const { return topLine() + rows_; }
    const Line& line(long long number) const;
    std::string text(Point from, Point to) const;   // `to` is not included
    void wordAt(Point at, Point& from, Point& to) const;
    int cursorX() const { return x_; }
    int cursorY() const { return y_; }
    bool cursorVisible() const { return cursorVisible_; }
    int cursorStyle() const { return cursorStyle_; }   // 0 the default, 1-2 block, 3-4 underline, 5-6 bar
    bool altScreen() const { return alt_; }
    bool appCursorKeys() const { return appCursor_; }
    bool bracketedPaste() const { return bracketedPaste_; }
    bool focusEvents() const { return focusEvents_; }
    int mouseMode() const { return mouseMode_; }       // 0, 1000 clicks, 1002 drags too, 1003 every move
    bool sgrMouse() const { return sgrMouse_; }
    const std::string& title() const { return title_; }
    std::string takeReplies() { std::string out; out.swap(replies_); return out; }   // answers to questions the program asked
    void setColors(uint32_t fg, uint32_t bg) { answerFg_ = fg; answerBg_ = bg; }       // 0xRRGGBB, for programs that ask
    static int charWidth(uint32_t cp);
    static void appendUtf8(std::string& out, uint32_t cp);

private:
    struct Saved { int x = 0, y = 0; uint32_t fg = 0, bg = 0; uint8_t attrs = 0; bool origin = false, wrap = false; bool lines[2] = {false, false}; int charset = 0; };
    struct Param { int value = -1; bool sub = false; };
    enum class State { Text, Escape, Charset, EscapeSkip, Csi, String, StringEscape };
    void put(uint32_t cp);
    void control(unsigned char c);
    void escape(unsigned char c);
    void csi(char final);
    void osc();
    void sgr(const std::vector<Param>& p);
    void mode(int number, bool on, bool isPrivate);
    void lineFeed();
    void reverseLineFeed();
    void scroll(int n);                     // positive moves the text up
    void moveTo(int x, int y);
    void eraseCells(int row, int from, int to);
    void pushHistory(Line&& line);
    void setAlt(bool on, bool saveCursor);
    void saveCursor();
    void restoreCursor();
    void reset();
    Cell blank() const { Cell c; c.bg = bg_; return c; }
    Line& row(int y);

    int cols_, rows_;
    size_t historyLimit_;
    std::deque<Line> history_;
    long long dropped_ = 0;
    std::vector<Line> screen_, other_;      // the shown screen, and the normal one while a program uses the alternate
    int x_ = 0, y_ = 0, top_ = 0, bottom_ = 0;
    int otherX_ = 0, otherY_ = 0;
    uint32_t fg_ = 0, bg_ = 0, last_ = ' ';
    uint8_t attrs_ = 0;
    bool pendingWrap_ = false, autoWrap_ = true, insert_ = false, origin_ = false, newLineMode_ = false;
    bool alt_ = false, appCursor_ = false, bracketedPaste_ = false, focusEvents_ = false, sgrMouse_ = false, cursorVisible_ = true;
    int mouseMode_ = 0, cursorStyle_ = 0;
    bool lineDrawing_[2] = {false, false};
    int charset_ = 0, charsetSlot_ = 0;
    std::vector<bool> tabs_;
    Saved saved_[2];
    State state_ = State::Text;
    char stringKind_ = 0;
    std::string seq_, title_, replies_;
    uint32_t utf8_ = 0, utf8Min_ = 0, answerFg_ = 0xD0D0D0, answerBg_ = 0x202020;
    int utf8Left_ = 0;
};
