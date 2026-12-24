// The built-in terminal in the main window: opening it, and which keys and clicks go to it.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "Settings/SettingsManager.h"
#include "Syntax/SyntaxHighlighter.h"
#include "Terminal/Pty.h"
#include "UI/StatusBar.h"
#include "UI/Titlebar.h"
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;

float Application::bottomInset() const { return statusbar_->height() + terminal_.height(); }

std::string Application::terminalDir() const { return !sidebarRoot_.empty() ? sidebarRoot_ : !openFilePath_.empty() ? fs::path(openFilePath_).parent_path().string() : std::string(); }

void Application::openTerminalIn(const std::string& dir) {
    std::string command = SettingsManager::instance().get<std::string>("terminal_command", "");
    if (command.empty()) { if (!terminal_.open(dir)) setStatus("The shell could not be started"); return; }
    for (size_t at = 0; (at = command.find("$dir", at)) != std::string::npos; at += dir.size()) command.replace(at, 4, dir);
    if (!Pty::launch(command, dir)) setStatus("terminal_command could not be started");
}

void Application::openTerminalHere() { openTerminalIn(!openFilePath_.empty() ? fs::path(openFilePath_).parent_path().string() : sidebarRoot_); }

void Application::newTerminal() { if (!terminal_.open(terminalDir())) setStatus("The shell could not be started"); }

void Application::showTerminal(bool on) {
    if (!on) { terminal_.hide(); return; }
    terminal_.show(terminalDir());
    if (!terminal_.visible()) setStatus("The shell could not be started");
}

// The key first moves the focus to a terminal that is already shown, then hides it.
void Application::toggleTerminal() { showTerminal(!terminal_.focused()); }

void Application::setStatus(const std::string& text) { pluginStatusText_ = text; pluginStatusUntil_ = SDL_GetTicks() + 3000; }

void Application::layoutTerminal(int ww, int wh) { terminal_.layout(fontAtlas(), uiFontAtlas(), static_cast<float>(ww), static_cast<float>(wh) - statusbar_->height(), static_cast<float>(wh)); }

void Application::drawTerminal(float wh) {
    if (!terminal_.visible()) return;
    const SyntaxColor back = syntax_->backgroundColor(), text = syntax_->scopeColor(0);
    const auto& theme = ThemeEngine::instance();
    terminal_.draw(fontAtlas(), boldFontAtlas(), uiFontAtlas(), {{back.r, back.g, back.b, 1.f}, {text.r, text.g, text.b, 1.f}, theme.caretColor(), theme.selectionColor(), caretStyle_ == "solid" ? 0 : caretBlinkMs_}, wh);
}

// Keys and text for the terminal, before anything else sees them. False leaves the event to the window.
bool Application::handleTerminalKey(const SDL_Event& e) {
    if (e.type != SDL_KEYDOWN && e.type != SDL_TEXTINPUT && e.type != SDL_TEXTEDITING) return false;
    if (sidebarFocus_ || goto_.active || (find_.active && !findEditorFocus_)) terminal_.setFocused(false);   // the focus went on to one of these
    if (!terminal_.focused() || aboutOpen_ || assocOpen_ || closeConfirmOpen_ || commandPalette_.active || pluginQuickPanel_.active || pluginInputPanel_.active) return false;
    if (titlebar_->isMenuOpen() || tabDropdownOpen_ || tabContextOpen_ || sidebarContextOpen_ || editorContextOpen_ || statusPopup_ != StatusPopup::None) return false;
    if (e.type == SDL_KEYDOWN) {
        const auto sym = e.key.keysym.sym;
        const bool ctrl = (e.key.keysym.mod & KMOD_CTRL) != 0, shift = (e.key.keysym.mod & KMOD_SHIFT) != 0, alt = (e.key.keysym.mod & KMOD_ALT) != 0;
        const bool switches = ctrl && !alt && (sym == SDLK_TAB || sym == SDLK_PAGEUP || sym == SDLK_PAGEDOWN);
        if (switches) terminal_.setFocused(false);   // on to another file
        if (switches || sym == SDLK_F11 || (alt && sym == SDLK_F4) || (ctrl && !alt && (sym == SDLK_BACKQUOTE || sym == SDLK_0))) return false;
        if (ctrl && shift && !alt && (sym == SDLK_p || sym == SDLK_f || sym == SDLK_n)) return false;
    }
    terminal_.handleKey(e);
    return true;
}

bool Application::handleTerminalMouse(const SDL_Event& e) {
    if (e.type == SDL_MOUSEBUTTONDOWN && terminal_.contains(static_cast<float>(e.button.y))) {
        sidebarFocus_ = false; acActive_ = false;
        if (find_.active) findEditorFocus_ = true;
    }
    int ww = 0, wh = 0;
    SDL_GetWindowSize(window_, &ww, &wh);
    if (!terminal_.handleMouse(e, static_cast<float>(mouseX_), static_cast<float>(mouseY_))) return false;
    if (e.type == SDL_MOUSEMOTION) {
        mouseX_ = e.motion.x; mouseY_ = e.motion.y;
        const auto pointer = terminal_.pointer();
        SDL_Cursor* cursor = terminal_.dragging() ? nullptr : pointer == TerminalPanel::Pointer::Resize ? panelResizeCursor_ : pointer == TerminalPanel::Pointer::Text ? textCursor_ : SDL_GetDefaultCursor();
        if (cursor) SDL_SetCursor(cursor);
    }
    layoutTerminal(ww, wh);
    return true;
}
