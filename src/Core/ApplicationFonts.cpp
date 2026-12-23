// The editor font: finding the installed fixed-width faces, choosing one and loading it.
#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "Settings/SettingsManager.h"
#include <SDL2/SDL.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <functional>

namespace fs = std::filesystem;

namespace {

std::string lowered(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::vector<fs::path> fontFolders() {
    std::vector<fs::path> folders;
    auto under = [&](const char* variable, const char* rest) { if (const char* base = std::getenv(variable)) folders.push_back(fs::path(base) / rest); };
#ifdef _WIN32
    under("WINDIR", "Fonts"); under("LOCALAPPDATA", "Microsoft/Windows/Fonts");
#elif __APPLE__
    folders = {"/System/Library/Fonts", "/Library/Fonts"}; under("HOME", "Library/Fonts");
#else
    folders = {"/usr/share/fonts", "/usr/local/share/fonts"}; under("HOME", ".local/share/fonts"); under("HOME", ".fonts");
#endif
    return folders;
}

// Calls visit(name, path) for each upright, regular-weight fixed-width font until it returns true.
void visitFixedFonts(const std::function<bool(const std::string&, const std::string&)>& visit) {
    FT_Library library;
    if (FT_Init_FreeType(&library)) return;
    bool done = false;
    for (const fs::path& folder : fontFolders()) {
        std::error_code ec;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !done && !ec && it != end; it.increment(ec)) {
            const std::string ext = lowered(it->path().extension().string());
            if (ext != ".ttf" && ext != ".otf" && ext != ".ttc") continue;
            FT_Face face;
            if (FT_New_Face(library, it->path().string().c_str(), 0, &face)) continue;
            const std::string style = face->style_name ? face->style_name : "";
            const bool slanted = lowered(style).find("italic") != std::string::npos || lowered(style).find("oblique") != std::string::npos;
            const bool latin = FT_Get_Char_Index(face, 'a') != 0 && FT_Get_Char_Index(face, '{') != 0;
            if (FT_IS_FIXED_WIDTH(face) && latin && face->family_name && !slanted && !(face->style_flags & (FT_STYLE_FLAG_ITALIC | FT_STYLE_FLAG_BOLD)))
                done = visit(std::string(face->family_name) + (style.empty() || style == "Regular" || style == "Roman" || style == "Book" ? "" : " " + style), it->path().string());
            FT_Done_Face(face);
        }
    }
    FT_Done_FreeType(library);
}

std::string defaultFontPath() {
    static const char* candidates[] = {
#ifdef _WIN32
        "C:/Windows/Fonts/consola.ttf","C:/Windows/Fonts/CascadiaMono.ttf","C:/Windows/Fonts/CascadiaCode.ttf","C:/Windows/Fonts/cour.ttf","C:/Windows/Fonts/lucon.ttf",
#elif __APPLE__
        "/System/Library/Fonts/SFNSMono.ttf","/System/Library/Fonts/Menlo.ttc",
#else
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
#endif
        nullptr
    };
    for (int i = 0; candidates[i]; ++i) if (fs::exists(candidates[i])) return candidates[i];
    return "";
}

}  // namespace

// The file of the "font_face" setting, or the platform's default when it is unset or not installed.
const std::string& Application::editorFontPath() {
    const std::string face = SettingsManager::instance().get<std::string>("font_face", "");
    if (!editorFontPath_.empty() && face == editorFontFace_) return editorFontPath_;
    editorFontFace_ = face;
    editorFontPath_ = defaultFontPath();
    if (face.empty() || (face == "Consolas" && lowered(editorFontPath_).find("consola") != std::string::npos)) return editorFontPath_;
    visitFixedFonts([&](const std::string& name, const std::string& path) {
        if (lowered(name) != lowered(face)) return false;
        editorFontPath_ = path;
        return true;
    });
    return editorFontPath_;
}

bool Application::loadEditorFont(int size) {
    const std::string& path = editorFontPath();
    if (path.empty()) return false;
    const size_t line = selections_.empty() ? 0 : lineOfPos(selections_[0].cursor);
    const float offset = line * fontAtlas().lineHeight() - scrollY_;
    fontAtlas().destroy();
    if (!fontAtlas().init(path, size, backingScale(), fontBold_)) return false;
    fontSize_ = size;
    boldAtlasSize_ = 0;
    scrollY_ = std::max(0.f, line * fontAtlas().lineHeight() - offset);
    maxLineWidthDirty_ = true;
    visualLines_.clear();
    return true;
}

void Application::openFontPicker() { openGotoWithPrefix("|"); }

void Application::updateFontResults(const std::string& pattern) {
    if (fontNames_.empty()) {
        visitFixedFonts([&](const std::string& name, const std::string&) { fontNames_.push_back(name); return false; });
        std::sort(fontNames_.begin(), fontNames_.end());
        fontNames_.erase(std::unique(fontNames_.begin(), fontNames_.end()), fontNames_.end());
    }
    const std::string needle = lowered(pattern), active = SettingsManager::instance().get<std::string>("font_face", "");
    for (const std::string& name : fontNames_) {
        if (!needle.empty() && lowered(name).find(needle) == std::string::npos) continue;
        goto_.items.push_back(name);
        goto_.subtexts.push_back(name == active ? "current" : "");
        goto_.data.push_back(name);
    }
}

void Application::setFontFace(const std::string& name) {
    auto& settings = SettingsManager::instance();
    settings.set("font_face", name);
    settings.save();
    loadEditorFont(fontSize_);
}
