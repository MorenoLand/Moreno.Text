// `moreno_text.exe --selftest <result file>` runs the editing commands against scratch buffers and
// writes PASS/FAIL lines, so command behavior can be checked without driving the UI.
#include "Core/Application.h"
#include "Core/SymbolIndex.h"
#include "UI/Gutter.h"
#include "UI/Titlebar.h"
#include "Renderer/FontAtlas.h"
#include <SDL2/SDL.h>
#include <cmath>
#include <filesystem>
#include <fstream>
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

    std::ofstream out(resultPath, std::ios::binary | std::ios::trunc);
    out << report.str() << (failures ? "FAILED " : "ALL PASSED ") << failures << "\n";
    return failures ? 1 : 0;
}
