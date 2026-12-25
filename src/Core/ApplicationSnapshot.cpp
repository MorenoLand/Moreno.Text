// `moreno_text.exe --snapshot <folder> [file or folder to open]` draws the main screens into an offscreen
// buffer and writes them as PNG files, so the look of the interface can be checked without showing a window.
#include "Core/Application.h"
#include "Core/SymbolIndex.h"
#include "Renderer/GLRenderer.h"
#include "Renderer/FontAtlas.h"
#include "UI/Titlebar.h"
#include <GL/glew.h>
#include <SDL2/SDL.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <zlib.h>

namespace fs = std::filesystem;

static void writePng(const fs::path& path, int w, int h, const std::vector<unsigned char>& rgb) {
    auto be32 = [](std::string& out, uint32_t v) { for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>((v >> shift) & 0xFF); };
    std::string raw;
    raw.reserve(static_cast<size_t>(h) * (static_cast<size_t>(w) * 3 + 1));
    for (int y = h - 1; y >= 0; --y) { raw += '\0'; raw.append(reinterpret_cast<const char*>(&rgb[static_cast<size_t>(y) * w * 3]), static_cast<size_t>(w) * 3); }
    uLongf packedSize = compressBound(static_cast<uLong>(raw.size()));
    std::string packed(packedSize, '\0');
    compress2(reinterpret_cast<Bytef*>(packed.data()), &packedSize, reinterpret_cast<const Bytef*>(raw.data()), static_cast<uLong>(raw.size()), 6);
    packed.resize(packedSize);
    std::ofstream out(path, std::ios::binary);
    auto chunk = [&](const std::string& type, const std::string& data) {
        std::string body = type + data, size, crc;
        be32(size, static_cast<uint32_t>(data.size()));
        be32(crc, static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(body.data()), static_cast<uInt>(body.size()))));
        out << size << body << crc;
    };
    std::string header;
    be32(header, static_cast<uint32_t>(w)); be32(header, static_cast<uint32_t>(h));
    header += std::string("\x08\x02\x00\x00\x00", 5);
    out << std::string("\x89PNG\r\n\x1a\n", 8);
    chunk("IHDR", header); chunk("IDAT", packed); chunk("IEND", "");
}

int Application::runSnapshots(const std::string& folder) {
    std::error_code ec;
    fs::create_directories(folder, ec);
    int w = 0, h = 0;
    SDL_GL_GetDrawableSize(window_, &w, &h);
    GLuint fbo = 0, color = 0;
    glGenFramebuffers(1, &fbo); glGenTextures(1, &color);
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 1;
    auto save = [&](const char* name) {
        std::vector<unsigned char> rgb(static_cast<size_t>(w) * h * 3);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, rgb.data());
        writePng(fs::path(folder) / (std::string(name) + ".png"), w, h, rgb);
    };
    auto shoot = [&](const char* name) { update(); render(); render(); save(name); };
    shoot("editor");
    {   // rows that are only partly scrolled in, with the marks beside the line numbers
        for (int line = 3; line < 30; line += 3) bookmarks_.insert(line);
        scrollY_ = fontAtlas().lineHeight() * 2.6f; mouseX_ = static_cast<int>(sidebarWidth_) + 12; mouseY_ = 200;
        shoot("scrolled");
        bookmarks_.clear(); scrollY_ = 0.f; mouseX_ = mouseY_ = 0;
        titlebar_->setMenuVisible(true); shoot("menu_bar"); titlebar_->setMenuVisible(false);
    }
    {   // the terminal: what a shell prints, and a sheet with all colors, styles and lines
        std::ofstream sheet(fs::path(folder) / "sheet.txt", std::ios::binary);
        for (const char* style : {"0", "1", "2", "3", "4", "7", "9"}) { sheet << "\x1b[" << style << "mstyle " << style << "\x1b[0m "; }
        sheet << "\r\n";
        for (int base : {30, 90}) { for (int i = 0; i < 8; ++i) sheet << "\x1b[" << base + i << "mcolor" << i << "\x1b[0m " << "\x1b[" << base + 10 + i << "m  \x1b[0m "; sheet << "\r\n"; }
        for (int i = 16; i < 88; ++i) sheet << "\x1b[48;5;" << i << "m ";
        sheet << "\x1b[0m\r\n\xe2\x95\xad\xe2\x94\x80\xe2\x94\x80\xe2\x94\xac\xe2\x94\x80\xe2\x95\xae \xe2\x94\x8f\xe2\x94\x81\xe2\x94\xb3\xe2\x94\x81\xe2\x94\x93 \xe2\x95\x94\xe2\x95\x90\xe2\x95\xa6\xe2\x95\x90\xe2\x95\x97 \xe2\x96\x81\xe2\x96\x82\xe2\x96\x83\xe2\x96\x84\xe2\x96\x85\xe2\x96\x86\xe2\x96\x87\xe2\x96\x88 \xe2\x96\x91\xe2\x96\x92\xe2\x96\x93\r\n";
        sheet << "\xe2\x94\x9c\xe2\x94\x80\xe2\x94\x80\xe2\x94\xbc\xe2\x94\x80\xe2\x94\xa4 \xe2\x94\xa3\xe2\x94\x81\xe2\x95\x8b\xe2\x94\x81\xe2\x94\xab \xe2\x95\xa0\xe2\x95\x90\xe2\x95\xac\xe2\x95\x90\xe2\x95\xa3 \xe2\x9c\x93 \xe2\x9c\x97 \xe2\x86\x92 \xe4\xbd\xa0\xe5\xa5\xbd\r\n";
        sheet << "\xe2\x95\xb0\xe2\x94\x80\xe2\x94\x80\xe2\x94\xb4\xe2\x94\x80\xe2\x95\xaf \xe2\x94\x97\xe2\x94\x81\xe2\x94\xbb\xe2\x94\x81\xe2\x94\x9b \xe2\x95\x9a\xe2\x95\x90\xe2\x95\xa9\xe2\x95\x90\xe2\x95\x9d\r\n";
        sheet.close();
        const auto run = [&](const std::string& command, uint32_t ms) { terminal_.write(command); for (const uint32_t end = SDL_GetTicks() + ms; SDL_GetTicks() < end; SDL_Delay(10)) { SDL_PumpEvents(); update(); render(); } };
        openTerminalIn(sidebarRoot_); run("", 1500);
        const auto focus = [&] { terminal_.setFocused(false); terminal_.setFocused(true); };   // starts the caret's blinking over, so it is in the picture
        run("git -c safe.directory=* -c color.ui=always log --oneline --graph --stat -4\r", 2500); focus(); shoot("terminal");
        openTerminalIn(folder); run("", 1500);
#ifdef _WIN32
        run("chcp 65001\r", 500); run("cls & type sheet.txt\r", 1500);
#else
        run("clear; cat sheet.txt\r", 1500);
#endif
        focus(); shoot("terminal_colors");
        terminal_.setFocused(false); shoot("terminal_unfocused");
        find_.active = true; shoot("terminal_find"); find_.active = false;
        terminal_.closeAll();
    }
    sidebarDividerHover_ = true; shoot("divider"); sidebarDividerHover_ = false;
    fullscreen_ = true;   // already set, so the mode doesn't touch the hidden window
    selections_[0] = SelRange(lineStartForLine(std::min<size_t>(7, totalLines() - 1)));
    toggleDistractionFree(); shoot("distraction_free");
    wrapColumn_ = 50; shoot("distraction_free_50"); wrapColumn_ = 0;
    toggleDistractionFree(); fullscreen_ = false;
    lineNumbers_ = highlightLine_ = false; drawSpaces_ = "all"; shoot("no_line_numbers"); lineNumbers_ = highlightLine_ = true; drawSpaces_ = "selection";
    auto indexing = std::make_shared<IndexJob>();
    indexing->total = 1204; indexing->done = 312; indexing->startedAt -= std::chrono::seconds(1);
    indexJob_ = indexing; shoot("indexing");
    openIndexStatus(); shoot("index_running");
    indexJob_.reset(); startIndexing();
    while (indexJob_) { pollIndexing(); SDL_Delay(5); }
    updateGotoResults(); shoot("index_status"); goto_.active = false;
    saveCurrentTab();
    std::vector<size_t> open;
    for (size_t i = 0; i < tabs_.size(); ++i) { open.push_back(i); tabs_[i].dirty = true; if (tabs_[i].text.empty()) tabs_[i].text = "text"; }
    loadTab(activeTab_); closeTabs(open); shoot("close_several"); cancelClose();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &color);
    return 0;
}
