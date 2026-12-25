// `moreno_text.exe --selftest <result file>` runs the editing commands against scratch buffers and
// writes PASS/FAIL lines, so command behavior can be checked without driving the UI.
#include "Core/Application.h"
#include "Core/SymbolIndex.h"
#include "Settings/SettingsManager.h"
#include "Syntax/SublimeSyntax.h"
#include "Syntax/SyntaxHighlighter.h"
#include "Terminal/TerminalScreen.h"
#include "UI/Gutter.h"
#include "UI/Titlebar.h"
#include "Renderer/FontAtlas.h"
#include <SDL2/SDL.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <sstream>

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

int Application::runSelfTest(const std::string& resultPath) {
    std::ostringstream report;
    int failures = 0;
    auto check = [&](const char* name, bool ok, const std::string& detail = std::string()) {
        report << (ok ? "PASS " : "FAIL ") << name;
        if (!ok && !detail.empty()) report << " -> " << detail;
        report << "\n";
        if (!ok) ++failures;
    };
    auto fresh = [&](const std::string& text, size_t cursor = 0) {
        newBuffer();
        textBuffer = text;
        invalidateLineIndex();
        selections_.clear(); selections_.emplace_back(cursor);
        dirty_ = false;
    };
    auto click = [&](float x, float y) {
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
        SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.clicks = 1; e.button.x = static_cast<int>(x); e.button.y = static_cast<int>(y);
        SDL_PushEvent(&e); handleEvents();
        e.type = SDL_MOUSEBUTTONUP; SDL_PushEvent(&e); handleEvents();
    };

    {   // distraction-free: a column in the middle of the window
        const int savedWrap = wrapColumn_;
        const bool wrapped = wordWrap_;
        fresh("first\n" + std::string(100, 'x') + "\nlast");
        fullscreen_ = true;   // already set, so the mode doesn't touch the hidden window
        wordWrap_ = false; wrapColumn_ = 40;
        toggleDistractionFree(); syncRows();
        int ww = 0, wh = 0; SDL_GetWindowSize(window_, &ww, &wh);
        const float left = editorArea().textX, column = 40.f * static_cast<float>(fontAtlas().getGlyph(' ').advance), rightGap = static_cast<float>(ww) - left - column;
        check("the column has the same room on both sides", std::abs(left - rightGap) <= 2.f, std::to_string(left) + " and " + std::to_string(rightGap));
        check("long lines wrap at the column", rowCount() == 5 && rowAt(1).end - rowAt(1).start == 40, std::to_string(rowCount()) + " rows");
        const float rowTop = titlebar_->height() + tabBarH_ + fontAtlas().ascent() + 5.f;
        const float space = static_cast<float>(fontAtlas().getGlyph(' ').advance);
        click(left + 2.f * space + 1.f, rowTop + 2.f);
        check("a click lands on the letter under it", selections_[0].cursor == 2, std::to_string(selections_[0].cursor));
        click(20.f, rowTop + fontAtlas().lineHeight() + 2.f);
        check("a click in the margin goes to the start of the row", selections_[0].cursor == 6, std::to_string(selections_[0].cursor));
        check("the title bar is hidden", titlebar_->height() == 0.f);
        toggleDistractionFree(); syncRows();
        check("the title bar is back", titlebar_->height() == 30.f);
        check("leaving brings the gutter and the wrap setting back", !gutter_->hidden() && !wordWrap_ && rowCount() == 3);
        fullscreen_ = false; wrapColumn_ = savedWrap; wordWrap_ = wrapped;
    }

    {   // the symbol index
        const fs::path dir = fs::path(resultPath).parent_path() / "selftest_index";
        std::error_code ec;
        fs::remove_all(dir, ec); fs::create_directories(dir / "node_modules", ec);
        auto write = [&](const char* name, const std::string& text) { std::ofstream(dir / name, std::ios::binary) << text; };
        write("a.py", "def alpha():\n    pass\n\ndef shared():\n    pass\n");
        write("b.cpp", "int beta(int x) {\n  return x;\n}\n\nclass Gamma {};\nvoid shared() {\n}\n");
        write("notes.txt", "def ignored():\n");
        write("node_modules/c.py", "def skipped():\n");
        auto finish = [&] { for (int i = 0; i < 1000 && indexJob_; ++i) { SDL_Delay(5); pollIndexing(); } };
        loadFolder(dir.string());
        pollIndexing();
        check("opening a folder starts the index", indexJob_ != nullptr);
        finish();
        check("source files are read, the rest is left out", symbolIndex_ && symbolIndex_->files.size() == 2 && symbolIndex_->symbolCount == 5, symbolIndex_ ? std::to_string(symbolIndex_->files.size()) + " files, " + std::to_string(symbolIndex_->symbolCount) + " symbols" : "no index");
        write("a.py", "\n\ndef alpha():\n    pass\n");
        startIndexing(); finish();
        check("a second run reads only the changed file", symbolIndex_->filesRead == 1 && symbolIndex_->symbolCount == 4, std::to_string(symbolIndex_->filesRead) + " read, " + std::to_string(symbolIndex_->symbolCount) + " symbols");
        fresh("alpha", 2);
        gotoDefinition(); finish();
        check("goto definition opens the file at its new line", openFile_ == "a.py" && lineOfPos(selections_[0].cursor) == 2, openFile_ + ":" + std::to_string(lineOfPos(selections_[0].cursor)));
        fresh("alpha beta", 2);
        gotoDefinition(); selections_[0] = SelRange(8); finish();
        check("no jump once the caret has moved on", openFile_ != "a.py" && selections_[0].cursor == 8);
        std::string text; float part = 0.f;
        indexJob_ = std::make_shared<IndexJob>(); indexJob_->total = 1204; indexJob_->done = 301;
        check("a run that just began is not shown", !indexProgress(text, part));
        indexJob_->startedAt -= std::chrono::seconds(1);
        check("progress has the count and the part done", indexProgress(text, part) && text == "Indexing 301 of 1,204" && part == 0.25f, text);
        indexJob_.reset();
        openIndexStatus();
        const size_t rows = goto_.items.size();
        check("the status lists the state, the run, the folder and the action", rows == 4 && goto_.items[0] == "Up to date" && goto_.subtexts[2] == "2 files, 4 symbols" && goto_.items[3] == "Index Again", rows > 2 ? goto_.subtexts[2] : std::to_string(rows) + " rows");
        int ww = 0, wh = 0; SDL_GetWindowSize(window_, &ww, &wh);
        click(static_cast<float>(ww) / 2.f, titlebar_->height() + tabBarH_ + 8.f + 38.f + 24.f * 3.f + 12.f);
        check("clicking Index Again starts a full run", indexJob_ != nullptr && goto_.active);
        finish();
        check("the full run reads every file", symbolIndex_ && symbolIndex_->filesRead == 2);
        click(5.f, static_cast<float>(wh) - 60.f);
        check("clicking outside closes the list", !goto_.active);
        closeFolder(); pollIndexing();
        check("closing the folder drops the index", !symbolIndex_ && !indexJob_);
        fs::remove_all(dir, ec);
    }

    {   // settings that show or hide things
        auto& settings = SettingsManager::instance();
        auto with = [&](const char* key, const auto& value) { settings.set(key, value); loadCaretSettings(); render(); };
        fresh("one\ntwo");
        with("line_numbers", true); const float wide = gutter_->width();
        with("line_numbers", false); const float narrow = gutter_->width();
        check("the gutter shrinks without line numbers", narrow > 0.f && narrow < wide, std::to_string(narrow) + " of " + std::to_string(wide));
        with("line_numbers", true);
        check("the gutter is back with line numbers", gutter_->width() == wide);
        with("highlight_line", false); check("highlight_line is read", !highlightLine_); with("highlight_line", true);
        with("draw_white_space", std::string("all")); check("draw_white_space is read", drawSpaces_ == "all"); with("draw_white_space", std::string("selection"));
    }

    {   // quitting and coming back, in a data folder of its own
        auto& settings = SettingsManager::instance();
        const fs::path dir = fs::path(resultPath).parent_path() / "selftest_quit";
        const std::string savedLocal = paths_.localDir;
        std::error_code ec;
        fs::remove_all(dir, ec); fs::create_directories(dir / "files", ec);
        paths_.localDir = (dir / "local").string();
        auto start = [&](std::initializer_list<const char*> names) {   // one tab per file, each with unsaved text
            tabs_.clear(); editorGroups_.clear(); activeTab_ = activeGroup_ = 0; running_ = true;
            for (const char* name : names) { std::ofstream(dir / "files" / name, std::ios::binary) << "on disk"; openFile((dir / "files" / name).string()); textBuffer = "unsaved"; invalidateLineIndex(); dirty_ = true; }
            saveCurrentTab();
        };
        auto disk = [&](const char* name) { std::ifstream in(dir / "files" / name, std::ios::binary); std::string text; std::getline(in, text); return text; };
        auto answer = [&](CloseAnswer wanted) {   // clicks that button; false when it isn't there
            int ww = 0, wh = 0; SDL_GetWindowSize(window_, &ww, &wh);
            const CloseConfirmLayout l = closeConfirmLayout(static_cast<float>(ww), static_cast<float>(wh));
            for (auto& b : l.buttons) if (b.answer == wanted) { click(b.x + b.w * 0.5f, l.by + l.bh * 0.5f); return true; }
            return false;
        };
        settings.set("hot_exit", true);
        start({"a.txt", "b.txt"}); quit();
        check("hot exit quits without asking", !running_ && !closeConfirmOpen_);
        noSession_ = false; saveSession(true); noSession_ = true;
        settings.set("remember_open_files", false);
        check("unsaved text comes back even when files are not remembered", loadSession() && tabs_.size() == 2 && tabs_[0].text == "unsaved" && tabs_[0].dirty, std::to_string(tabs_.size()) + " tabs");
        start({"a.txt"}); textBuffer = std::string(kHotLimit + 1, 'x'); invalidateLineIndex(); quit();
        check("text too large to keep is asked about", running_ && closeConfirmOpen_);
        SDL_Event escape{}; escape.type = SDL_KEYDOWN; escape.key.keysym.sym = SDLK_ESCAPE; SDL_PushEvent(&escape); handleEvents();
        check("escape stays", running_ && !closeConfirmOpen_ && !quitting_);
        settings.set("hot_exit", false);
        start({"a.txt", "b.txt"}); quit();
        check("without hot exit every file is asked about", running_ && closeConfirmOpen_ && closeConfirmIndex_ == 0);
        answer(CloseAnswer::Save);
        check("Save writes the file and asks about the next", disk("a.txt") == "unsaved" && running_ && closeConfirmOpen_ && closeConfirmIndex_ == 1, disk("a.txt") + ", " + std::to_string(closeConfirmIndex_));
        answer(CloseAnswer::Discard);
        check("Don't Save leaves the file and quits", disk("b.txt") == "on disk" && !running_ && tabs_.size() == 2, disk("b.txt"));
        noSession_ = false; saveSession(true); noSession_ = true;
        check("nothing comes back when files are not remembered", !loadSession());
        settings.set("remember_open_files", true);
        check("remembered files come back as they are on disk", loadSession() && tabs_.size() == 2 && tabs_[1].text == "on disk" && !tabs_[1].dirty);
        quitDiscard_.clear(); quitting_ = false; running_ = true;
        loadFolder((dir / "files").string()); sidebarVisible_ = false;
        noSession_ = false; saveSession(true); noSession_ = true;
        sidebarVisible_ = true;
        check("a hidden side bar stays hidden", loadSession() && !sidebarRoot_.empty() && !sidebarVisible_);
        closeFolder();
        start({"a.txt", "b.txt", "c.txt"}); quit(); answer(CloseAnswer::DiscardAll);
        check("Don't Save All ends the quit", !running_ && !closeConfirmOpen_ && disk("a.txt") + disk("b.txt") + disk("c.txt") == "on diskon diskon disk");
        settings.set("hot_exit", true);
        // closing several tabs, from the tab menu
        auto menu = [&](size_t tab, int item) { tabContextOpen_ = true; tabContextIndex_ = tab; tabContextX_ = tabContextY_ = 60.f; click(80.f, 60.f + 2.f + 24.f * static_cast<float>(item) + 12.f); };
        auto names = [&] { std::string all; for (auto& tab : tabs_) all += tab.fileName + " "; return all; };
        start({"a.txt", "b.txt", "c.txt", "d.txt"}); menu(3, 1);
        check("Close Others asks about the first modified file", closeConfirmOpen_ && closeConfirmIndex_ == 0 && tabs_.size() == 4);
        answer(CloseAnswer::Save);
        check("then about the next", closeConfirmOpen_ && closeConfirmIndex_ == 1 && disk("a.txt") == "unsaved");
        answer(CloseAnswer::Discard);
        check("the last one has no Don't Save All", closeConfirmOpen_ && closeConfirmIndex_ == 2 && !answer(CloseAnswer::DiscardAll));
        answer(CloseAnswer::Save);
        check("then they close and the kept file is untouched", names() == "d.txt " && !closeConfirmOpen_ && textBuffer == "unsaved" && dirty_ && disk("b.txt") == "on disk" && disk("c.txt") == "unsaved", names());
        start({"a.txt", "b.txt", "c.txt", "d.txt"}); switchToTab(2); menu(0, 1); answer(CloseAnswer::Discard); answer(CloseAnswer::Cancel);
        check("Cancel keeps every tab and its text", names() == "a.txt b.txt c.txt d.txt " && activeTab_ == 2 && tabs_[1].dirty && tabs_[1].text == "unsaved" && !closeConfirmOpen_, names());
        menu(0, 1); answer(CloseAnswer::DiscardAll);
        check("Don't Save All closes the rest at once", names() == "a.txt " && textBuffer == "unsaved" && dirty_ && disk("d.txt") == "on disk", names());
        start({"a.txt", "b.txt", "c.txt"}); tabs_[0].dirty = false; tabs_[2].dirty = false; dirty_ = true; menu(1, 4);
        check("Close Unmodified keeps the file being edited", names() == "b.txt c.txt " && textBuffer == "unsaved", names());
        start({"a.txt", "b.txt", "c.txt"}); menu(0, 2);
        check("closing to the right asks about both", closeConfirmIndex_ == 1 && unsavedToAsk().size() == 2);
        answer(CloseAnswer::DiscardAll);
        check("and leaves the first", names() == "a.txt ", names());
        start({"a.txt", "b.txt"}); closeAllFiles(); answer(CloseAnswer::Discard);
        check("Close All Files asks about each", closeConfirmOpen_ && closeConfirmIndex_ == 1);
        answer(CloseAnswer::Discard);
        check("and ends with an empty tab", tabs_.size() == 1 && tabs_[0].filePath.empty() && textBuffer.empty(), names());
        dirty_ = false; paths_.localDir = savedLocal;
        fs::remove_all(dir, ec);
    }

    {   // colors: the first screen at once, the rest as it comes, and kept while typing and between tabs
        const fs::path dir = fs::path(resultPath).parent_path() / "selftest_colors";
        std::error_code ec;
        fs::remove_all(dir, ec); fs::create_directories(dir, ec);
        const auto until = [&](auto done) { const uint32_t start = SDL_GetTicks(); while (!done() && SDL_GetTicks() - start < 15000) SDL_Delay(2); return done(); };
        check("the syntaxes are ready", until([] { return SyntaxLibrary::shared().ready(); }) && SyntaxLibrary::shared().size() > 150, std::to_string(SyntaxLibrary::shared().size()));
        std::string java;
        while (java.size() < 300000) java += "public class A { int run(int n) { return n + 1; } } // note\n";
        std::ofstream(dir / "a.java", std::ios::binary) << java;
        std::ofstream(dir / "b.yaml", std::ios::binary) << "base: &base\n  role: !Ref Mine\nlast: 1\n";
        tabs_.clear(); editorGroups_.clear(); activeTab_ = activeGroup_ = 0;
        const uint64_t opened = SDL_GetPerformanceCounter();
        openFile((dir / "a.java").string()); update();
        const double ms = 1000.0 * static_cast<double>(SDL_GetPerformanceCounter() - opened) / static_cast<double>(SDL_GetPerformanceFrequency());
        const auto colored = [&](size_t pos, const char* scope) { return syntax_->scopeNameAt(pos).find(scope) != std::string::npos; };
        const size_t lastNote = java.rfind("note");
        const bool early = until([&] { return colored(1, "storage.modifier"); });
        check("the first screen has its colors before the end of the file", early && !colored(lastNote, "comment"), std::to_string(ms) + " ms");
        report << "     opened with colors in " << ms << " ms\n";
        check("the rest follows", until([&] { return colored(lastNote, "comment"); }));
        openFile((dir / "b.yaml").string()); update();
        const size_t last = textBuffer.find("last");
        check("a yaml anchor and tag leave the lines after them alone", until([&] { return colored(last, "meta.mapping.key"); }) && colored(textBuffer.find("!Ref"), "storage.type.tag-handle") && syntax_->scopeNameAt(last).find("meta.property") == std::string::npos, syntax_->scopeNameAt(last));
        openFile((dir / "a.java").string()); update();
        check("going back to a file shows all its colors at once", colored(1, "storage.modifier") && colored(lastNote, "comment"));
        selections_.clear(); selections_.emplace_back(0); insertText("\n\n");
        check("colors move with the text while typing", colored(3, "storage.modifier") && colored(lastNote + 2, "comment") && !colored(0, "storage.modifier"));
        dirty_ = false; tabs_.clear(); editorGroups_.clear(); activeTab_ = activeGroup_ = 0; newBuffer();
        fs::remove_all(dir, ec);
    }

    {   // side bar: folders stay open when files change, and the divider can be dragged
        const fs::path dir = fs::path(resultPath).parent_path() / "selftest_sidebar";
        std::error_code ec;
        fs::remove_all(dir, ec); fs::create_directories(dir / "one" / "two" / "three", ec);
        std::ofstream(dir / "one" / "two" / "three" / "deep.txt") << "x";
        const float savedWidth = sidebarWidth_;
        loadFolder(dir.string());
        const auto row = [&](const char* name) { for (const SidebarRow& r : sidebarRows()) if (r.node && r.node->name == name) return r.y; return -1.f; };
        const float top = titlebar_->height() + tabBarH_;
        const auto toggle = [&](const char* name) { click(60.f, top + row(name) - sidebarScrollY_ + 6.f); };
        toggle("one"); toggle("two"); toggle("three");
        check("folders open by clicking", row("deep.txt") > 0.f);
        check("the side bar starts with the folders", !openFilesShown_ && sidebarFilesH() == 0.f);
        const auto changed = [&](const char* name) { std::ofstream(dir / "one" / "two" / name) << "x"; sidebarRefreshAt_ = 0; sidebarRefreshPending_ = true; update(); };
        changed("new.txt"); changed("newer.txt");
        check("folders stay open when files change", row("newer.txt") > 0.f && row("deep.txt") > 0.f);
        toggle("one"); changed("third.txt");
        check("a closed folder stays closed", row("two") < 0.f);
        toggle("one");
        check("opening it again shows what was open inside", row("deep.txt") > 0.f && row("third.txt") > 0.f);
        refreshFolder();
        check("refreshing keeps folders open", row("deep.txt") > 0.f);
        const auto mouse = [&](uint32_t type, int x, int y, bool held) {
            SDL_Event e{}; e.type = type;
            if (type == SDL_MOUSEMOTION) { e.motion.x = x; e.motion.y = y; e.motion.state = held ? SDL_BUTTON_LMASK : 0; }
            else { e.button.button = SDL_BUTTON_LEFT; e.button.clicks = 1; e.button.x = x; e.button.y = y; }
            SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_PushEvent(&e); handleEvents();
        };
        const int edge = static_cast<int>(sidebarWidth_), y = static_cast<int>(top) + 200;
        mouse(SDL_MOUSEMOTION, edge + 2, y, false);
        check("the divider shows the resize cursor", sidebarDividerHover_ && sidebarResizeCursor_ && SDL_GetCursor() == sidebarResizeCursor_);
        mouse(SDL_MOUSEBUTTONDOWN, edge + 2, y, true); mouse(SDL_MOUSEMOTION, 330, y, true);
        check("dragging the divider resizes the side bar", sidebarWidth_ == 330.f, std::to_string(sidebarWidth_));
        mouse(SDL_MOUSEMOTION, 300, 10, true); mouse(SDL_MOUSEBUTTONUP, 300, 10, false);
        check("the drag goes on over the title bar and ends there", sidebarWidth_ == 300.f && !sidebarResizing_, std::to_string(sidebarWidth_));
        mouse(SDL_MOUSEMOTION, 600, y, false);
        check("the cursor changes back away from the divider", !sidebarDividerHover_ && SDL_GetCursor() != sidebarResizeCursor_);
        SDL_Event close{}; close.type = SDL_WINDOWEVENT; close.window.event = SDL_WINDOWEVENT_CLOSE; close.window.windowID = SDL_GetWindowID(window_);
        SDL_PushEvent(&close); handleEvents();
        check("closing from the taskbar quits", !running_);
        running_ = true;
        sidebarWidth_ = savedWidth;
        SettingsManager::instance().set("sidebar_width", static_cast<int>(savedWidth)); SettingsManager::instance().save();
        closeFolder();
        fs::remove_all(dir, ec);
    }

    {   // the menu bar is optional; the logo button always has the menus
        const auto opens = [&](float x) { render(); click(x, 15.f); const bool open = titlebar_->isMenuOpen(); titlebar_->closeMenuPopup(); return open; };
        check("the menu bar is off by default", !menuChecked("Toggle Menu Bar") && !opens(60.f));
        check("the logo button opens the menus", opens(16.f));
        toggleMenuBar();
        check("the menu bar can be shown", menuChecked("Toggle Menu Bar") && opens(60.f));
        toggleMenuBar();
        check("and hidden again", !menuChecked("Toggle Menu Bar") && !opens(60.f));
    }

    {   // the built-in terminal, with a real shell
        const fs::path dir = fs::path(resultPath).parent_path() / "selftest_terminal";
        std::error_code ec;
        fs::create_directories(dir, ec);
        const auto shown = [&] { const TerminalScreen* s = terminal_.screen(); return s ? s->text({s->firstLine(), 0}, {s->endLine() - 1, s->cols()}) : std::string(); };
        const auto line = [&] { const TerminalScreen* s = terminal_.screen(); const long long n = s ? s->topLine() + s->cursorY() : 0; return s ? s->text({n, 0}, {n, s->cols()}) : std::string(); };
        const auto until = [&](auto done) { for (const uint32_t end = SDL_GetTicks() + 15000; SDL_GetTicks() < end; SDL_Delay(5)) { SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); update(); render(); if (done()) return true; } return false; };
        const auto has = [&](const std::string& text) { return until([&] { return shown().find(text) != std::string::npos; }); };
        const auto key = [&](SDL_Keycode sym, Uint16 mod = 0) { SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_Event e{}; e.type = SDL_KEYDOWN; e.key.keysym.sym = sym; e.key.keysym.mod = mod; SDL_PushEvent(&e); handleEvents(); };
        const auto type = [&](const std::string& text) { for (const char c : text) { SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_Event e{}; e.type = SDL_TEXTINPUT; e.text.text[0] = c; SDL_PushEvent(&e); handleEvents(); } };
        const auto mouse = [&](uint32_t what, float x, float y, int button = SDL_BUTTON_LEFT) {
            SDL_Event e{}; e.type = what;
            if (what == SDL_MOUSEMOTION) { e.motion.x = static_cast<int>(x); e.motion.y = static_cast<int>(y); }
            else { e.button.button = static_cast<Uint8>(button); e.button.clicks = 1; e.button.x = static_cast<int>(x); e.button.y = static_cast<int>(y); }
            SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT); SDL_PushEvent(&e); handleEvents(); render();
        };
        int ww = 0, wh = 0; SDL_GetWindowSize(window_, &ww, &wh);
        fresh("text\n");
        render();
        const float before = editorArea().bottom;
        openTerminalIn(dir.string()); render();
        check("the terminal opens below the text", terminal_.visible() && terminal_.focused() && std::abs(before - editorArea().bottom - terminal_.height()) < 1.f);
        check("the shell starts in the folder", has("selftest_terminal"), shown());
#ifdef _WIN32
        const std::string sum = "set /a 6*7", color = "prompt $E[32mok$G$E[0m", wait = "ping -n 60 127.0.0.1", ready = "ok>";
#else
        const std::string sum = "echo $((6*7))", color = "PS1='\\033[32mok>\\033[0m'", wait = "sleep 60", ready = "ok>";
#endif
        type(sum); key(SDLK_RETURN);
        check("a command runs", has("42"), shown());
        check("typing does not reach the text", textBuffer == "text\n", textBuffer);
        key(SDLK_UP);
        check("the arrow keys bring back commands", until([&] { const std::string now = line(); return now.size() > sum.size() && now.compare(now.size() - sum.size(), sum.size(), sum) == 0; }), line());
        key(SDLK_ESCAPE);
#ifndef _WIN32
        key(SDLK_u, KMOD_LCTRL);
#endif
        check("escape goes to the shell", until([&] { return line().find(sum) == std::string::npos; }) && terminal_.visible(), line());
        type(color); key(SDLK_RETURN);
        check("colors", until([&] { const TerminalScreen* s = terminal_.screen(); const auto& cells = s->line(s->topLine() + s->cursorY()).cells; return line() == ready && !cells.empty() && cells[0].fg == (TerminalScreen::kPalette | 2); }), shown());
        type(wait); key(SDLK_RETURN);
#ifdef _WIN32
        has("127.0.0.1: ");   // the program is running once it prints this
#else
        { const uint32_t started = SDL_GetTicks(); until([&] { return SDL_GetTicks() - started > 500; }); }
#endif
        key(SDLK_c, KMOD_LCTRL);
        check("ctrl+c stops a program", until([&] { return line() == ready; }), shown());
        const float top = static_cast<float>(wh) - bottomInset(), oldH = terminal_.height();
        const int oldRows = terminal_.screen()->rows();
        mouse(SDL_MOUSEMOTION, 300.f, top + 1.f);
        check("its edge shows the resize cursor", panelResizeCursor_ && SDL_GetCursor() == panelResizeCursor_);
        mouse(SDL_MOUSEBUTTONDOWN, 300.f, top + 1.f); mouse(SDL_MOUSEMOTION, 300.f, top - 79.f); mouse(SDL_MOUSEBUTTONUP, 300.f, top - 79.f);
        check("dragging the edge resizes it", std::abs(terminal_.height() - oldH - 80.f) < 1.f && terminal_.screen()->rows() > oldRows, std::to_string(terminal_.height()));
        type(sum + "+1"); key(SDLK_RETURN);
        check("the shell goes on after that", has("43"), shown());
        const float cellW = static_cast<float>(fontAtlas().getGlyph(' ').advance), gridY = static_cast<float>(wh) - bottomInset() + 32.f + fontAtlas().lineHeight() * static_cast<float>(terminal_.screen()->cursorY());
        until([&] { return line().compare(0, ready.size(), ready) == 0; });
        mouse(SDL_MOUSEBUTTONDOWN, 9.f, gridY); mouse(SDL_MOUSEMOTION, 9.f + 2.f * cellW, gridY); mouse(SDL_MOUSEBUTTONUP, 9.f + 2.f * cellW, gridY);
        check("text can be selected", terminal_.selectedText().size() == 2, terminal_.selectedText());
        for (int i = 0; i < 40; ++i) terminal_.write("echo line\r");
        until([&] { const TerminalScreen* s = terminal_.screen(); return s->topLine() - s->firstLine() > 30; });
        check("lines that scroll off are kept", terminal_.screen()->topLine() - terminal_.screen()->firstLine() > 30);
        key(SDLK_BACKQUOTE, KMOD_LCTRL | KMOD_LSHIFT);
        check("the key hides it", !terminal_.visible() && terminal_.count() == 1 && std::abs(editorArea().bottom - before) < 1.f);
        type("a");
        check("then typing is for the text again", textBuffer == "atext\n", textBuffer);
        key(SDLK_BACKQUOTE, KMOD_LCTRL | KMOD_LSHIFT); render();
        check("and shows it with the same shell", terminal_.focused() && terminal_.count() == 1 && shown().find("43") != std::string::npos);
        click(editorArea().textX + 40.f, editorArea().top + 60.f);
        type("b");
        check("a click in the text takes the focus", !terminal_.focused() && terminal_.visible() && textBuffer.find('b') != std::string::npos, textBuffer);
        newTerminal(); render();
        check("a second terminal", terminal_.count() == 2 && terminal_.focused());
        until([&] { return !line().empty(); });
        terminal_.write("exit\r");
        check("a shell that ends closes its tab", until([&] { return terminal_.count() == 1; }) && terminal_.focused() && shown().find("43") != std::string::npos);
        terminal_.write("exit\r");
        check("the last one closes the panel", until([&] { return terminal_.count() == 0; }) && !terminal_.visible() && std::abs(editorArea().bottom - before) < 1.f);
        SettingsManager::instance().set("terminal_shell", std::string("no-such-shell.exe"));
        openTerminalIn(dir.string());
#ifdef _WIN32
        check("a shell that can't start is reported", !terminal_.visible() && pluginStatusText_.find("could not be started") != std::string::npos, pluginStatusText_);
#else
        check("a shell that can't start is reported", has("ended with code"), shown());
#endif
        terminal_.closeAll();
        SettingsManager::instance().set("terminal_shell", std::string()); SettingsManager::instance().set("terminal_height", 240); SettingsManager::instance().save();
        dirty_ = false;
        fs::remove_all(dir, ec);
    }

    std::ofstream out(resultPath, std::ios::binary | std::ios::trunc);
    out << report.str() << (failures ? "FAILED " : "ALL PASSED ") << failures << "\n";
    return failures ? 1 : 0;
}
