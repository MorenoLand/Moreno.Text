// Actions the nested menus call directly: syntax by name, indentation settings.
#include "Core/Application.h"
#include <filesystem>
#include <cstdlib>
#include <cstring>
#include "Settings/SettingsManager.h"
#include "Syntax/SyntaxHighlighter.h"
#include <algorithm>

#ifdef None
#undef None
#endif

void Application::convertIndentationMenu(bool toSpaces) { convertIndentation(toSpaces); }

void Application::setSyntaxByName(const std::string& name) {
    if (name == "Automatic") {
        if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName.clear();
        detectSyntax();
    } else {
        syntax_->setLanguageByName(name);
        if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName = name;
        applySyntaxSettings();
    }
    syntaxDirty_ = true; indentsDirty_ = true;
    syntax_->parse(textBuffer);
}

void Application::setTabWidth(int width) {
    tabSize_ = std::clamp(width, 1, 16);
    syntax_->setTabSize(tabSize_);
    SettingsManager::instance().set("tab_size", tabSize_);
    SettingsManager::instance().save();
}

void Application::setIndentUsingSpaces(bool spaces) {
    useTabs_ = !spaces;
    syntax_->setUseTabs(useTabs_);
    SettingsManager::instance().set("translate_tabs_to_spaces", spaces);
    SettingsManager::instance().save();
}

void Application::detectIndentation() { guessIndent(); }

std::vector<std::string> Application::encodingNames() {
    std::vector<std::string> names;
    extern std::vector<std::string> allEncodingNames();
    return allEncodingNames();
}

void Application::clearRecentFiles() {
    recentFiles_.clear();
    saveRecentFiles();
}

void Application::removeDeletedRecentFiles() {
    std::error_code ec;
    recentFiles_.erase(std::remove_if(recentFiles_.begin(), recentFiles_.end(), [&](const std::string& path) { return !std::filesystem::exists(path, ec); }), recentFiles_.end());
    saveRecentFiles();
}

// Stops looking at Find in Files results and closes the find panel.
void Application::cancelFindInFiles() {
    find_.active = false;
    findPanelIsInFiles_ = false;
    pluginStatusText_ = "Find in Files cancelled";
    pluginStatusUntil_ = SDL_GetTicks() + 2000;
}

// Mac OS 9 line endings: the buffer keeps LF, and the file is written with CR.
void Application::useMacLineEndings() {
    convertLineEndings(false);
    if (!openFilePath_.empty()) macLineEndingFiles_.insert(openFilePath_);
    dirty_ = true;
}

// Whether a menu entry names a state that is currently on.
bool Application::menuChecked(const std::string& label) const {
    auto number = [&](const char* prefix) { return label.rfind(prefix, 0) == 0 ? std::atoi(label.c_str() + std::strlen(prefix)) : -1; };
    if (label == "Word Wrap") return wordWrap_;
    if (label == "Spell Check") return spellCheck_;
    if (label == "Toggle Bold Text") return fontBold_;
    if (label == "Toggle Side Bar") return sidebarVisible_;
    if (label == "Toggle Open Files") return openFilesShown_;
    if (label == "Toggle Menu Bar") return SettingsManager::instance().get<bool>("menu_visible", false);
    if (label == "Toggle Hex View") return binaryView_ && hexPaths_.count(openFilePath_) > 0;
    if (label == "Vi Mode") return viOn_;
    if (label == "Toggle Minimap") return minimapVisible_;
    if (label == "Show Console") return consoleOpen_;
    if (label == "Show Terminal") return terminal_.visible();
    if (label == "Save All on Build") return SettingsManager::instance().get<bool>("save_all_on_build", true);
    if (label == "Indent Using Spaces") return !useTabs_;
    if (label == "Indent Using Tabs") return useTabs_;
    if (label == "Ruler: None") return rulers_.empty();
    if (label == "Word Wrap Column: Automatic") return wrapColumn_ <= 0;
    if (int n = number("Tab Width: "); n > 0) return tabSize_ == n;
    if (int n = number("Word Wrap Column: "); n > 0) return wrapColumn_ == n;
    if (int n = number("Ruler: "); n > 0) return std::find(rulers_.begin(), rulers_.end(), n) != rulers_.end();
    if (label.rfind("Line Endings: ", 0) == 0) {
        const bool mac = macLineEndingFiles_.count(openFilePath_) != 0;
        const size_t end = textBuffer.find('\n');
        const bool windows = !mac && end != std::string::npos && end > 0 && textBuffer[end - 1] == '\r';
        return label == "Line Endings: Mac OS 9" ? mac : label == "Line Endings: Windows" ? windows : !mac && !windows;
    }
    return syntax_ && syntax_->languageName() == label;
}
