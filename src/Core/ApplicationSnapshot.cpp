// `moreno_text.exe --snapshot <folder> [file or folder to open]` draws the main screens into an offscreen
// buffer and writes them as PNG files, so the look of the interface can be checked without showing a window.
#include "Core/Application.h"
#include "Renderer/GLRenderer.h"
#include "Renderer/FontAtlas.h"
#include "UI/Titlebar.h"
#include <GL/glew.h>
#include <SDL2/SDL.h>
#include <filesystem>
#include <fstream>
#include <functional>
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
    auto motion = [&](int x, int y) { mouseX_ = x; mouseY_ = y; SDL_Event e{}; e.type = SDL_MOUSEMOTION; e.motion.x = x; e.motion.y = y; return e; };
    auto press = [&](int x, int y) { SDL_Event e{}; e.type = SDL_MOUSEBUTTONDOWN; e.button.button = SDL_BUTTON_LEFT; e.button.clicks = 1; e.button.x = x; e.button.y = y; return e; };
    int titleMid = static_cast<int>(titlebar_->height() / 2.f);
    shoot("editor");
    titlebar_->handleEvent(press(56, titleMid), window_);
    shoot("menu");
    titlebar_->handleEvent(motion(90, static_cast<int>(titlebar_->height()) + 100), window_);
    shoot("menu_hover");
    auto shootMenuWindow = [&](const char* name) {   // the native popup window: the menu at its own origin, cut to its panels
        float x = 0.f, y = 0.f, pw = 0.f, ph = 0.f;
        titlebar_->getMenuPopupBounds(uiFontAtlas(), x, y, pw, ph);
        int w = 0, h = 0; SDL_GetWindowSize(window_, &w, &h);
        GLRenderer::beginFrame();
        glClearColor(0.f, 0.f, 0.f, 1.f); glClear(GL_COLOR_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);
        for (const SDL_Rect& r : titlebar_->menuPanelsInPopup(uiFontAtlas())) { glScissor(r.x, h - r.y - r.h, r.w, r.h); titlebar_->drawMenuPopup(uiFontAtlas(), x, y); }
        glDisable(GL_SCISSOR_TEST);
        save(name);
        GLRenderer::endFrame();
    };
    shootMenuWindow("menu_window");
    titlebar_->closeMenuPopup();
    titlebar_->handleEvent(press(473, titleMid), window_); render();
    for (int row = 0; row < 24 && titlebar_->menuPanelsInPopup(uiFontAtlas()).size() < 2; ++row) titlebar_->handleEvent(motion(490, static_cast<int>(titlebar_->height()) + 14 + 24 * row), window_);
    shootMenuWindow("menu_flyout");
    titlebar_->closeMenuPopup();
    titlebar_->handleEvent(press(250, titleMid), window_); titlebar_->handleEvent(motion(262, static_cast<int>(titlebar_->height()) + 14 + 24 * 8), window_); shoot("menu_checks");
    titlebar_->closeMenuPopup();
    motion(0, 0);
    commandPalette(); shoot("palette"); commandPalette_.query = "sel"; commandPalette_.cursor = commandPalette_.anchor = 3; updateCommandPalette(); shoot("palette_query"); commandPalette_.active = false;
    commandGotoSymbol(); shoot("goto_symbol"); goto_.active = false;
    commandFind(); find_.query = "std"; find_.qCur = find_.qAnc = 3; findAllMatches(); shoot("find");
    commandReplace(); motion(30, h - 40); shoot("replace"); motion(0, 0); find_.active = false;
    motion(60, static_cast<int>(titlebar_->height()) + 18); tabHoverIndex_ = 0; dirty_ = true; tabs_[activeTab_].dirty = true; selections_[0] = SelRange(lineStartForLine(17), lineStartForLine(20) + 6); shoot("hover_selection");
    dirty_ = false; tabs_[activeTab_].dirty = false; selections_[0] = SelRange(0); tabHoverIndex_ = static_cast<size_t>(-1); motion(0, 0);
    tabDropdownOpen_ = true; shoot("tab_list"); tabDropdownOpen_ = false;
    tabContextOpen_ = true; tabContextIndex_ = activeTab_; tabContextX_ = 260.f; tabContextY_ = 60.f; tabContextHover_ = 1; shoot("tab_menu"); tabContextOpen_ = false;
    acActive_ = true; acItems_ = {"measureText", "measureCache_", "maxLineWidth_"}; acSelected_ = 0; shoot("autocomplete"); acActive_ = false; acItems_.clear();
    closeConfirmOpen_ = true; closeConfirmIndex_ = activeTab_; shoot("close_confirm"); closeConfirmOpen_ = false;
    showAbout(); shoot("about"); aboutOpen_ = false;
    consoleOpen_ = true; shoot("console"); consoleOpen_ = false;
    statusPopup_ = StatusPopup::Indent; popupX_ = 1000.f; popupY_ = 500.f; popupSelected_ = 1; shoot("indent_popup"); statusPopup_ = StatusPopup::None;
    showFileAssociations(); shoot("associations"); assocOpen_ = false;
    for (auto& child : sidebarTree_.children) if (child.folder) { child.expanded = true; refreshSidebarNode(child); }
    motion(60, 170); shoot("sidebar_open"); motion(0, 0);
    sidebarContextItems_ = sidebarMenuItems(true, false); sidebarContextX_ = 60.f; sidebarContextY_ = 130.f; sidebarContextHover_ = 1; sidebarContextOpen_ = true; shoot("sidebar_menu"); sidebarContextOpen_ = false;
    commandGotoAnything(); goto_.query = "gu"; goto_.cur = goto_.anc = 2; updateGotoResults(); shoot("goto_file"); goto_.active = false;
    openFontPicker(); updateGotoResults(); shoot("fonts"); goto_.active = false;
    revealInSidebar(); shoot("reveal");
    setLayoutColumns(2); shoot("split"); setLayoutColumns(1);
    minimapVisible_ = false; shoot("no_minimap"); minimapVisible_ = true;
    focusSidebar(); shoot("side_bar_focus"); sidebarFocus_ = false;
    titlebar_->setMenuVisible(false); shoot("menu_hidden"); titlebar_->setMenuVisible(true);
    {
        const size_t previous = activeTab_;
        const std::string picture = fs::absolute(fs::path(folder) / "editor.png").string();
        openFile(picture); shoot("image");
        if (ImageView* image = imageFor(openFilePath_, binaryView_)) { image->zoom = 4.f; image->panX = 1400.f; image->panY = 900.f; }
        shoot("image_zoomed"); toggleHexView(); shoot("bytes"); hexPaths_.clear();
        closeTabNow(activeTab_); switchToTab(previous);
    }
    toggleFold(lineOfPos(textBuffer.find("{\n"))); selections_[0] = SelRange(lineStartForLine(30), lineStartForLine(33) + 9); shoot("folded"); unfoldAll(); selections_[0] = SelRange(0);
    refreshDiffHunks(true);
    const std::string before = textBuffer;
    textBuffer.erase(lineStartForLine(6), lineStartForLine(8) - lineStartForLine(6)); textBuffer.insert(lineStartForLine(12), "// a line that was not there before\n"); textBuffer.insert(lineStartForLine(16), "changed "); invalidateLineIndex(); syntaxDirty_ = true;
    refreshDiffHunks(true); toggleInlineDiff(); shoot("inline_diff"); inlineDiffOpen_.clear(); textBuffer = before; invalidateLineIndex(); syntaxDirty_ = true;
    minimapVisible_ = false; textBuffer.insert(lineStartForLine(3), "    // " + std::string("a long comment that keeps going so that it has to continue on more than one row of the window ") + "and then goes on for a while longer, past the edge again, to show that the later rows line up with the first\n");
    invalidateLineIndex(); syntaxDirty_ = true; toggleWordWrap(); selections_[0] = SelRange(lineStartForLine(3) + 40, lineStartForLine(3) + 190); shoot("wrapped"); setLayoutColumns(2); shoot("wrapped_split"); setLayoutColumns(1); toggleWordWrap(); minimapVisible_ = true;
    textBuffer = before; selections_[0] = SelRange(0); invalidateLineIndex(); syntaxDirty_ = true;
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo); glDeleteTextures(1, &color);
    return 0;
}
