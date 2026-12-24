#include "Terminal/TerminalScreen.h"
#include <iostream>
#include <string>

static int failures = 0;

static void check(const char* name, bool ok, const std::string& got = std::string()) {
    if (ok) return;
    std::cerr << "FAIL " << name << (got.empty() ? "" : " -> " + got) << "\n";
    ++failures;
}

// The text of row `y` of the screen.
static std::string row(const TerminalScreen& s, int y) { return s.text({s.topLine() + y, 0}, {s.topLine() + y, s.cols()}); }

int main() {
    {
        TerminalScreen s(10, 3);
        s.feed("one\r\ntwo\r\nthree\r\nfour");
        check("lines scroll up", row(s, 0) == "two" && row(s, 2) == "four", row(s, 0));
        check("scrolled lines are kept", s.topLine() - s.firstLine() == 1 && s.text({0, 0}, {0, 10}) == "one");
        check("the cursor is after the text", s.cursorX() == 4 && s.cursorY() == 2);
        s.feed("\x1b[1;2HX\x1b[K");
        check("moving and erasing", row(s, 0) == "tX", row(s, 0));
        s.feed("\x1b[2J");
        check("clearing the screen", row(s, 0).empty() && row(s, 2).empty());
    }
    {
        TerminalScreen s(5, 3);
        s.feed("abcdefg");
        check("long lines wrap", row(s, 0) == "abcde" && row(s, 1) == "fg");
        check("wrapped lines are copied as one", s.text({0, 0}, {1, 5}) == "abcdefg", s.text({0, 0}, {1, 5}));
        s.feed("\r\x1b[Aabcde");
        check("the last column waits before wrapping", s.cursorX() == 4 && s.cursorY() == 0);
        s.feed("\r\n");
        check("and a line feed then moves down once", s.cursorY() == 1 && s.cursorX() == 0);
    }
    {
        TerminalScreen s(20, 2);
        s.feed("\x1b[31mr\x1b[1;4;38;5;200mp\x1b[38;2;1;2;3;48:2::4:5:6mt\x1b[0mn\x1b[97;41mb\x1b[4:0mu");
        const auto& c = s.line(0).cells;
        check("palette color", c[0].fg == (TerminalScreen::kPalette | 1) && c[0].attrs == 0);
        check("256 colors and attributes", c[1].fg == (TerminalScreen::kPalette | 200) && c[1].attrs == (TerminalScreen::Bold | TerminalScreen::Underline));
        check("true color in both spellings", c[2].fg == (TerminalScreen::kRgb | 0x010203) && c[2].bg == (TerminalScreen::kRgb | 0x040506));
        check("reset", c[3].fg == 0 && c[3].bg == 0 && c[3].attrs == 0);
        check("bright and background colors", c[4].fg == (TerminalScreen::kPalette | 15) && c[4].bg == (TerminalScreen::kPalette | 1));
        s.feed("\x1b[2;1H\x1b[K");
        check("erasing keeps the background color", s.line(1).cells[19].bg == (TerminalScreen::kPalette | 1));
    }
    {
        TerminalScreen s(10, 5);
        s.feed("1\r\n2\r\n3\r\n4\r\n5\x1b[2;4r\x1b[4;1H\n");
        check("a scroll region moves only its lines", row(s, 0) == "1" && row(s, 1) == "3" && row(s, 2) == "4" && row(s, 3).empty() && row(s, 4) == "5");
        check("and keeps them out of the history", s.topLine() == s.firstLine());
        s.feed("\x1b[2;1H\x1b[L");
        check("inserting a line", row(s, 1).empty() && row(s, 2) == "3" && row(s, 3) == "4");
        s.feed("\x1b[M");
        check("deleting a line", row(s, 1) == "3" && row(s, 2) == "4" && row(s, 3).empty());
        s.feed("\x1b[r\x1b[1;1Habcdef\x1b[1;2H\x1b[2P\x1b[@Z");
        check("deleting and inserting characters", row(s, 0) == "aZdef", row(s, 0));
        s.feed("\x1b[3X");
        check("erasing characters", row(s, 0) == "aZ", row(s, 0));
    }
    {
        TerminalScreen s(10, 3);
        s.feed("shell\x1b[?1049h\x1b[Hfull\x1b[?1h\x1b[?2004h\x1b[?1002;1006h");
        check("the second screen", s.altScreen() && row(s, 0) == "full");
        check("modes", s.appCursorKeys() && s.bracketedPaste() && s.mouseMode() == 1002 && s.sgrMouse());
        s.feed("\x1b[?1049l\x1b[?1002l");
        check("back to the first one", !s.altScreen() && row(s, 0) == "shell" && s.cursorX() == 5 && s.mouseMode() == 0);
    }
    {
        TerminalScreen s(10, 2);
        s.feed("\xe4\xbd\xa0\xe5\xa5\xbd!");
        check("wide characters take two cells", s.cursorX() == 5 && s.line(0).cells[0].width == 2 && s.line(0).cells[1].width == 0);
        check("and are copied once", row(s, 0) == "\xe4\xbd\xa0\xe5\xa5\xbd!", row(s, 0));
        s.feed("\rx");
        check("writing over half of one removes it", s.line(0).cells[0].cp == 'x' && s.line(0).cells[1].cp == ' ' && s.line(0).cells[1].width == 1);
        s.feed("\r\n\xc3");
        s.feed("\xa9\xff.");
        check("text split between two reads", row(s, 1) == "\xc3\xa9\xef\xbf\xbd.", row(s, 1));
        s.feed("\r\x1b[K\x1b(0lqk\x1b(B-");
        check("the line drawing set", row(s, 1) == "\xe2\x94\x8c\xe2\x94\x80\xe2\x94\x90-", row(s, 1));
    }
    {
        TerminalScreen s(10, 2);
        s.setColors(0x102030, 0x405060);
        s.feed("ab\x1b[6n\x1b[c\x1b]11;?\x07\x1b]0;my title\x1b\\");
        check("answers", s.takeReplies() == "\x1b[1;3R\x1b[?62;22c\x1b]11;rgb:4040/5050/6060\x1b\\");
        check("title", s.title() == "my title", s.title());
        s.feed("\x1b]52;c;x\x1b[31mz");
        check("a string that is cut off doesn't swallow the rest", s.line(0).cells[2].cp == 'z' && s.line(0).cells[2].fg == (TerminalScreen::kPalette | 1));
    }
    {
        TerminalScreen s(10, 4);
        s.feed("a\r\nb\r\nc\r\nd");
        s.resize(6, 2);
        check("a smaller window keeps the cursor line", row(s, 0) == "c" && row(s, 1) == "d" && s.cursorY() == 1);
        check("and moves the others to the history", s.text({0, 0}, {1, 6}) == "a\nb");
        s.resize(12, 4);
        s.feed("\r\n123456789012");
        check("a larger one uses the new room", row(s, 2) == "123456789012", row(s, 2));
        s.feed("\x1b[3J");
        check("clearing the history", s.firstLine() == s.topLine());
    }
    {
        TerminalScreen s(30, 2, 5);
        for (int i = 0; i < 20; ++i) s.feed("line\r\n");
        check("the history has a limit", s.topLine() - s.firstLine() == 5 && s.firstLine() == 14, std::to_string(s.firstLine()));
        s.feed("open C:/dir/file.txt:12 now");
        TerminalScreen::Point from, to;
        s.wordAt({s.topLine() + 1, 8}, from, to);
        check("a word is a whole path", s.text(from, to) == "C:/dir/file.txt:12", s.text(from, to));
    }
    std::cout << (failures ? "FAILED " : "OK ") << failures << "\n";
    return failures ? 1 : 0;
}
