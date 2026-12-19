#include "Core/Application.h"
#include "Renderer/FontAtlas.h"
#include "Renderer/GLRenderer.h"
#include "UI/Titlebar.h"
#include "UI/MenuBar.h"
#include "UI/SidebarMenu.h"
#include "Plugin/PluginHost.h"
#include "Settings/SettingsManager.h"
#include "Theme/ThemeEngine.h"
#include "Commands/KeyBindingManager.h"
#include "UI/Gutter.h"
#include "UI/LineEdit.h"
#include "UI/Minimap.h"
#include "UI/StatusBar.h"
#include "Syntax/SyntaxHighlighter.h"
#include "Syntax/SublimeSyntax.h"
#include "Theme/UiTheme.h"
#include "Platform/Platform.h"
#include "Core/FileBackedBuffer.h"
#include "Core/Version.h"
#include <nlohmann/json.hpp>
#include <SDL2/SDL.h>
#include <SDL2/SDL_syswm.h>
#include <GL/glew.h>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <filesystem>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <regex>
#include <chrono>
#include <cctype>
#include <future>
#include <thread>
#include <cmath>
#include <memory>
#include <unordered_map>
#include <array>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <limits.h>
#include <strings.h>
#elif !defined(_WIN32)
#include <unistd.h>
#include <strings.h>
#endif

#ifdef None
#undef None
#endif
#ifdef Status
#undef Status
#endif

extern GLuint gl_shaderProgram();
extern GLuint gl_vao();
extern GLuint gl_vbo();

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <dwmapi.h>
#endif

namespace fs = std::filesystem;

static constexpr const char* kTabContextItems[] = {
    "Close Tab",
    "Close Other Tabs",
    "Close Tabs to the Right",
    "Close Tabs to the Left",
    "Close Unmodified Tabs",
    "Close Unmodified Tabs to the Right",
    "Close Tabs With Deleted Files",
    "",
    "Split View",
    "",
    "New File",
    "Open File    Ctrl+O",
    "",
    "Diff With Current Tab..."
};

static float tabContextMenuWidth(FontAtlas& font);

static size_t nextUtf8Boundary(std::string_view text, size_t i) {
    if (i >= text.size()) return text.size();
    unsigned char c = static_cast<unsigned char>(text[i]);
    size_t step = 1;
    if (c >= 0xF0) step = 4;
    else if (c >= 0xE0) step = 3;
    else if (c >= 0xC0) step = 2;
    return std::min(text.size(), i + step);
}

static size_t prevUtf8(std::string_view text, size_t i) {
    if (i == 0) return 0;
    --i;
    while (i > 0 && (static_cast<unsigned char>(text[i]) & 0xC0) == 0x80) --i;
    return i;
}

static bool isWordByte(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || static_cast<unsigned char>(c) >= 0x80; }
static bool isBlankByte(char c) { return c == ' ' || c == '\t'; }

static size_t textWordRight(std::string_view t, size_t pos) {
    size_t n = t.size();
    while (pos < n && isBlankByte(t[pos])) ++pos;
    if (pos >= n) return n;
    if (t[pos] == '\r' || t[pos] == '\n') { if (t[pos] == '\r' && pos + 1 < n && t[pos + 1] == '\n') ++pos; return pos + 1; }
    bool word = isWordByte(t[pos]);
    while (pos < n && !isBlankByte(t[pos]) && t[pos] != '\n' && t[pos] != '\r' && isWordByte(t[pos]) == word) ++pos;
    return pos;
}

static size_t textWordLeft(std::string_view t, size_t pos) {
    while (pos > 0 && isBlankByte(t[pos - 1])) --pos;
    if (pos == 0) return 0;
    if (t[pos - 1] == '\n' || t[pos - 1] == '\r') { --pos; if (t[pos] == '\n' && pos > 0 && t[pos - 1] == '\r') --pos; return pos; }
    bool word = isWordByte(t[pos - 1]);
    while (pos > 0 && !isBlankByte(t[pos - 1]) && t[pos - 1] != '\n' && t[pos - 1] != '\r' && isWordByte(t[pos - 1]) == word) --pos;
    return pos;
}

static size_t subwordRight(std::string_view t, size_t pos) {
    size_t n = t.size();
    auto up = [&](size_t i) { return std::isupper(static_cast<unsigned char>(t[i])) != 0; };
    auto lo = [&](size_t i) { return std::islower(static_cast<unsigned char>(t[i])) != 0; };
    auto dg = [&](size_t i) { return std::isdigit(static_cast<unsigned char>(t[i])) != 0; };
    while (pos < n && isBlankByte(t[pos])) ++pos;
    if (pos >= n) return n;
    if (t[pos] == '\r' || t[pos] == '\n') return textWordRight(t, pos);
    if (!isWordByte(t[pos])) return textWordRight(t, pos);
    while (pos < n && t[pos] == '_') ++pos;
    if (pos >= n) return n;
    if (up(pos)) {
        size_t j = pos;
        while (j < n && up(j)) ++j;
        if (j - pos > 1) { if (j < n && lo(j)) --j; }
        else while (j < n && lo(j)) ++j;
        return j;
    }
    size_t j = pos;
    if (lo(pos)) while (j < n && lo(j)) ++j;
    else if (dg(pos)) while (j < n && dg(j)) ++j;
    else while (j < n && isWordByte(t[j]) && !up(j) && t[j] != '_') ++j;
    return std::max(j, pos + 1);
}

static size_t subwordLeft(std::string_view t, size_t pos) {
    auto up = [&](size_t i) { return std::isupper(static_cast<unsigned char>(t[i])) != 0; };
    auto lo = [&](size_t i) { return std::islower(static_cast<unsigned char>(t[i])) != 0; };
    auto dg = [&](size_t i) { return std::isdigit(static_cast<unsigned char>(t[i])) != 0; };
    while (pos > 0 && isBlankByte(t[pos - 1])) --pos;
    if (pos == 0) return 0;
    if (!isWordByte(t[pos - 1]) || t[pos - 1] == '\n') return textWordLeft(t, pos);
    while (pos > 0 && t[pos - 1] == '_') --pos;
    if (pos == 0) return 0;
    size_t j = pos;
    if (lo(j - 1)) { while (j > 0 && lo(j - 1)) --j; if (j > 0 && up(j - 1)) --j; }
    else if (up(j - 1)) { while (j > 0 && up(j - 1)) --j; }
    else if (dg(j - 1)) { while (j > 0 && dg(j - 1)) --j; }
    else while (j > 0 && isWordByte(t[j - 1]) && t[j - 1] != '_' && !up(j - 1) && !lo(j - 1) && !dg(j - 1)) --j;
    return std::min(j, pos - 1);
}

static size_t byteOffsetForRenderedX(FontAtlas& font, std::string_view line, float x) {
    if (line.empty() || x <= 0.f) return 0;
    float fullWidth = font.measureText(line);
    if (x >= fullWidth) return line.size();

    float pen = 0.f;
    size_t prev = 0;
    for (size_t i = 0; i < line.size();) {
        size_t next = nextUtf8Boundary(line, i);
        float adv = font.measureText(line.substr(i, next - i));
        if (x < pen + adv * 0.5f) return prev;
        pen += adv;
        prev = next;
        i = next;
    }
    return line.size();
}

#ifdef _WIN32
static constexpr UINT MorenoTabDropReadyMessage = WM_APP + 0x241;
static constexpr UINT MorenoTabDropPreviewMessage = WM_APP + 0x242;
static constexpr const char* MorenoWindowPropName = "MorenoText.MainWindow";

struct MorenoDropTargetSearch {
    POINT point{};
    HWND own = nullptr;
    HWND found = nullptr;
};

static BOOL CALLBACK findMorenoDropTargetProc(HWND hwnd, LPARAM lParam) {
    auto* search = reinterpret_cast<MorenoDropTargetSearch*>(lParam);
    if (!search || hwnd == search->own || !IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
    if (!GetPropA(hwnd, MorenoWindowPropName)) return TRUE;
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect) || !PtInRect(&rect, search->point)) return TRUE;
    int localY = search->point.y - rect.top;
    if (localY < 0 || localY > 160) return TRUE;
    search->found = hwnd;
    return FALSE;
}

static void sendMorenoTabDropPreview(HWND own) {
    int globalX = 0, globalY = 0;
    SDL_GetGlobalMouseState(&globalX, &globalY);
    MorenoDropTargetSearch search{};
    search.point = POINT{globalX, globalY};
    search.own = own;
    EnumWindows(findMorenoDropTargetProc, reinterpret_cast<LPARAM>(&search));
    if (!search.found) return;
    PostMessageA(search.found, MorenoTabDropPreviewMessage, static_cast<WPARAM>(globalX), static_cast<LPARAM>(globalY));
}
#endif

static std::string readLargeFileWindow(FileBackedBuffer& buffer, size_t startLine, uint64_t maxBytes,
                                       uint64_t& startByte, uint64_t& endByte) {
    constexpr size_t maxLines = 20000;
    startLine = std::min(startLine, buffer.lineCount() > 0 ? buffer.lineCount() - 1 : 0);
    startByte = buffer.lineStart(startLine);
    endByte = startByte;
    size_t line = startLine;
    while (line < buffer.lineCount() && line < startLine + maxLines) {
        uint64_t lineEnd = buffer.lineEnd(line);
        if (lineEnd > startByte + maxBytes && line > startLine) break;
        endByte = std::max(endByte, lineEnd);
        ++line;
        if (endByte >= startByte + maxBytes) break;
    }
    if (endByte <= startByte) endByte = std::min<uint64_t>(buffer.fileSize(), startByte + maxBytes);
    if (endByte > startByte + maxBytes && startByte + maxBytes < buffer.fileSize()) endByte = startByte + maxBytes;
    return buffer.readOriginal(startByte, endByte - startByte);
}

struct ConsoleBuf : std::streambuf {
    std::string& buf;
    ConsoleBuf(std::string& b) : buf(b) {}
    int overflow(int c) override { if (c != EOF) buf += (char)c; return c; }
    std::streamsize xsputn(const char* s, std::streamsize n) override { buf.append(s, n); return n; }
};

struct CloseConfirmLayout {
    float mw, mh, mx, my, by, bh;
    float saveX, saveW;
    float dontSaveX, dontSaveW;
    float cancelX, cancelW;
};

static std::string fitText(FontAtlas& font, const std::string& text, float maxW) {
    if (maxW <= 0.f) return {};
    if (font.measureText(text) <= maxW) return text;
    std::string out = text;
    const std::string suffix = "...";
    float suffixW = font.measureText(suffix);
    while (!out.empty() && font.measureText(out) + suffixW > maxW) out.pop_back();
    return out.empty() ? suffix : out + suffix;
}

static CloseConfirmLayout makeCloseConfirmLayout(FontAtlas& font, float windowW, float windowH, const std::string& fileName) {
    const std::string prompt = "Save changes to " + fileName + " before closing?";
    float promptW = font.measureText(prompt);
    float saveW = std::max(96.f, font.measureText("Save") + 36.f);
    float dontSaveW = std::max(112.f, font.measureText("Don't Save") + 36.f);
    float cancelW = std::max(96.f, font.measureText("Cancel") + 36.f);
    float gap = 14.f;
    float buttonsW = saveW + dontSaveW + cancelW + gap * 2.f;
    float mw = std::max({420.f, promptW + 44.f, buttonsW + 44.f});
    mw = std::min(mw, std::max(260.f, windowW - 32.f));
    float mh = 118.f;
    float mx = (windowW - mw) / 2.f;
    float my = (windowH - mh) / 2.f;
    float by = my + 76.f;
    float buttonsX = mx + (mw - buttonsW) / 2.f;
    return {mw, mh, mx, my, by, 26.f, buttonsX, saveW, buttonsX + saveW + gap, dontSaveW, buttonsX + saveW + gap + dontSaveW + gap, cancelW};
}

SDL_HitTestResult hitTestCallback(SDL_Window*, const SDL_Point* area, void* userdata) {
    auto* app = static_cast<Application*>(userdata);
    return app->titlebar_ ? app->titlebar_->hitTest(area->x, area->y, app->window_) : SDL_HITTEST_NORMAL;
}

static int compareCaseInsensitive(const char* a, const char* b) {
#ifdef _WIN32
    return _stricmp(a, b);
#else
    return strcasecmp(a, b);
#endif
}

static bool useExternalPopupWindow() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

static bool isBinaryData(std::string_view text) {
    size_t limit = std::min<size_t>(text.size(), 8192), controls = 0;
    for (size_t i = 0; i < limit;) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == 0) return true;
        if (c < 0x08 || (c > 0x0D && c < 0x20)) ++controls;
        if (c < 0x80) { ++i; continue; }
        size_t extra = c >= 0xF0 && c <= 0xF4 ? 3 : c >= 0xE0 && c <= 0xEF ? 2 : c >= 0xC2 && c <= 0xDF ? 1 : 0;
        if (extra == 0 || i + extra >= limit) return true;
        for (size_t j = 1; j <= extra; ++j) if ((static_cast<unsigned char>(text[i + j]) & 0xC0) != 0x80) return true;
        i += extra + 1;
    }
    return limit > 0 && controls * 100 > limit;
}

static std::string binaryHexText(std::string_view data) {
    constexpr char hex[] = "0123456789abcdef";
    size_t count = data.size();
    std::string result;
    result.reserve((count / 16 + 1) * 41);
    for (size_t offset = 0; offset < count; offset += 16) {
        size_t lineSize = std::min<size_t>(16, count - offset);
        for (size_t i = 0; i < lineSize; i += 2) {
            if (i) result += ' ';
            unsigned char first = static_cast<unsigned char>(data[offset + i]);
            result += hex[first >> 4]; result += hex[first & 0xF];
            if (i + 1 < lineSize) {
                unsigned char second = static_cast<unsigned char>(data[offset + i + 1]);
                result += hex[second >> 4]; result += hex[second & 0xF];
            }
        }
        result += '\n';
    }
    return result;
}

void Application::loadMoreBinaryText() {
    if (!binaryView_ || binaryLoadedBytes_ >= binaryFileSize_ || openFilePath_.empty()) return;
    std::ifstream file(openFilePath_, std::ios::binary);
    if (!file) return;
    constexpr size_t chunkSize = 256 * 1024;
    size_t wanted = static_cast<size_t>(std::min<uintmax_t>(chunkSize, binaryFileSize_ - binaryLoadedBytes_));
    std::string bytes(wanted, '\0');
    file.seekg(static_cast<std::streamoff>(binaryLoadedBytes_));
    file.read(bytes.data(), static_cast<std::streamsize>(wanted));
    size_t loaded = static_cast<size_t>(file.gcount());
    if (!loaded) { binaryLoadedBytes_ = binaryFileSize_; return; }
    bytes.resize(loaded);
    textBuffer += binaryHexText(bytes);
    binaryLoadedBytes_ += loaded;
    invalidateLineIndex();
    maxLineWidthDirty_ = true;
}

static void updatePluginQuickPanelResults(PluginQuickPanelState& panel) {
    panel.results.clear();
    auto lower = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return value;
    };
    std::string query = lower(panel.query);
    for (int i = 0; i < (int)panel.items.size(); ++i) {
        std::string searchable = panel.items[i];
        if (i < (int)panel.details.size()) for (const auto& detail : panel.details[i]) searchable += " " + detail;
        if (query.empty() || lower(searchable).find(query) != std::string::npos) panel.results.push_back(i);
    }
    panel.selected = panel.results.empty() ? -1 : 0;
    panel.scroll = 0;
}

static TabBuffer tabFromDetachedJson(const nlohmann::json& data) {
    TabBuffer tab;
    tab.fileName = data.value("file_name", "untitled");
    tab.filePath = data.value("file_path", "");
    tab.text = data.value("text", "");
    tab.dirty = data.value("dirty", true);
    tab.binaryView = data.value("binary_view", false);
    tab.scrollY = data.value("scroll_y", 0.f);
    tab.pluginSyntax = data.value("syntax", "");
    tab.pluginColorScheme = data.value("color_scheme", "");
    tab.manualSyntaxName = data.value("manual_syntax", "");
    size_t cursor = data.value("cursor", 0ull);
    if (cursor > tab.text.size()) cursor = tab.text.size();
    tab.selections.emplace_back(cursor);
    return tab;
}

static nlohmann::json detachedJsonFromTab(const TabBuffer& tab) {
    nlohmann::json data;
    data["file_name"] = tab.fileName;
    data["file_path"] = tab.filePath;
    data["text"] = tab.text;
    data["dirty"] = tab.dirty;
    data["binary_view"] = tab.binaryView;
    data["scroll_y"] = tab.scrollY;
    data["cursor"] = tab.selections.empty() ? 0 : tab.selections[0].cursor;
    data["syntax"] = tab.pluginSyntax;
    data["color_scheme"] = tab.pluginColorScheme;
    data["manual_syntax"] = tab.manualSyntaxName;
    return data;
}

static std::string lowerPathPart(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static bool startsWithText(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

static std::string inferSyntaxKey(const std::string& filePath, const std::string& fileName, const std::string& text) {
    std::string name = lowerPathPart(fileName.empty() ? std::filesystem::path(filePath).filename().string() : fileName);
    std::string path = lowerPathPart(filePath);
    std::string ext = std::filesystem::path(path).extension().string();
    if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
    if (name == "makefile" || name == "gnumakefile" || name == "bsdmakefile") return "makefile";
    if (name == "dockerfile" || name.rfind("dockerfile.", 0) == 0) return "dockerfile";
    if (name == "cmakelists.txt" || ext == "cmake") return "cmake";
    if (name == "go.mod" || name == "go.sum") return "go";
    if (name == ".gitignore" || name == ".gitattributes" || name == ".gitmodules") return "git";
    if (ext == "plist") return "xml";
    if (ext == "gradle" || ext == "kts") return "kotlin";
    if (ext == "tsx" || ext == "ts") return "ts";
    if (ext == "jsx" || ext == "mjs" || ext == "cjs") return "js";
    if (ext.empty() && startsWithText(text, "#!")) {
        size_t end = text.find('\n');
        std::string shebang = lowerPathPart(text.substr(0, end == std::string::npos ? text.size() : end));
        if (shebang.find("python") != std::string::npos) return "py";
        if (shebang.find("node") != std::string::npos || shebang.find("deno") != std::string::npos) return "js";
        if (shebang.find("ruby") != std::string::npos) return "rb";
        if (shebang.find("perl") != std::string::npos) return "pl";
        if (shebang.find("php") != std::string::npos) return "php";
        if (shebang.find("bash") != std::string::npos || shebang.find("zsh") != std::string::npos || shebang.find("sh") != std::string::npos) return "sh";
    }
    return ext;
}

// Set MORENO_STARTUP_LOG to a file path to get timestamps for each startup stage.
static void startupTick(const char* label) {
    static const auto t0 = std::chrono::steady_clock::now();
    const char* path = std::getenv("MORENO_STARTUP_LOG");
    if (!path) return;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    std::ofstream(path, std::ios::app) << ms << " ms  " << label << '\n';
}

Application& Application::instance() { static Application app; return app; }

// A launch with no arguments, or with file/folder arguments, is an ordinary window. The first one becomes the primary and holds a
// named mutex; later launches with files drop a request file in OpenRequests and exit, and the primary opens them as tabs.
bool Application::forwardToRunningInstance(int argc, char** argv) {
#ifdef _WIN32
    if (argc > 1 && argv[1][0] == '-') return false;   // --warm, --detached-tab, --selftest and the like are never forwarded
    initPaths();
    static HANDLE mutex = CreateMutexW(nullptr, FALSE, L"Local\\MorenoText.PrimaryWindow");
    bool taken = mutex && GetLastError() == ERROR_ALREADY_EXISTS;
    fs::path inbox = fs::path(paths_.localDir) / "OpenRequests";
    std::error_code ec;
    if (!taken) {
        primaryInstance_ = mutex != nullptr;
        fs::create_directories(inbox, ec);
        for (auto& entry : fs::directory_iterator(inbox, ec)) fs::remove(entry.path(), ec);   // leftovers from a crashed run
        return false;
    }
    std::string files;
    for (int i = 1; i < argc; ++i) {
        fs::path p = fs::absolute(argv[i], ec);
        if (!ec && fs::is_regular_file(p, ec)) files += p.string() + "\n";
    }
    if (files.empty()) return false;   // a folder or a missing path: let this process open its own window
    fs::create_directories(inbox, ec);
    fs::path request = inbox / (std::to_string(GetCurrentProcessId()) + "_" + std::to_string(GetTickCount64()) + ".req");
    fs::path partial = request; partial += ".tmp";
    { std::ofstream out(partial, std::ios::binary); out << files; if (!out) return false; }
    fs::rename(partial, request, ec);
    if (ec) return false;
    AllowSetForegroundWindow(ASFW_ANY);   // lets the primary come to the front for the click that launched this process
    return true;
#else
    (void)argc; (void)argv;
    return false;
#endif
}

void Application::pollOpenRequests() {
#ifdef _WIN32
    if (!primaryInstance_) return;
    uint32_t now = SDL_GetTicks();
    if (now - openRequestPollAt_ < 150) return;
    openRequestPollAt_ = now;
    std::error_code ec;
    fs::path inbox = fs::path(paths_.localDir) / "OpenRequests";
    std::vector<fs::path> requests;
    for (auto& entry : fs::directory_iterator(inbox, ec))
        if (entry.path().extension() == ".req") requests.push_back(entry.path());
    if (requests.empty()) return;
    std::sort(requests.begin(), requests.end());
    bool opened = false;
    for (auto& request : requests) {
        std::ifstream in(request, std::ios::binary);
        std::string line;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && fs::is_regular_file(line, ec)) { openFile(line); opened = true; }
        }
        in.close();
        fs::remove(request, ec);
    }
    if (opened && window_) {
        if (SDL_GetWindowFlags(window_) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window_);
        SDL_RaiseWindow(window_);
        if (nativeWindowHandle_) SetForegroundWindow(reinterpret_cast<HWND>(nativeWindowHandle_));
    }
#endif
}

int Application::run(int argc, char** argv) {
    if (forwardToRunningInstance(argc, argv)) return 0;
    if (!init(argc, argv)) {
        PluginHostPaths pluginPaths{paths_.exeDir, paths_.dataDir, paths_.packagesDir, paths_.installedPackagesDir, paths_.cacheDir, paths_.libDir};
        PluginHost::stop(pluginPaths);
        return 1;
    }
    for (int i = 1; i < argc; ++i) if (std::string(argv[i]) == "--file-associations") showFileAssociations();   // opens the dialog for installers and scripts
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::string(argv[i]) == "--selftest") {
            noSession_ = true;
            int code = runSelfTest(argv[i + 1]);
            shutdown();
            return code;
        }
    }
    while (running_) {
        if (warmIdle_) {
            handleEvents();
            pollWarmSpare();
            if (warmIdle_) { SDL_Delay(30); continue; }
        }
        static int frames = 0;
        if (frames < 3) startupTick("frame start");
        handleEvents(); pollOpenRequests(); autoScrollSelectionDrag();
        if (acPending_ && (Sint32)(SDL_GetTicks() - acDueAt_) >= 0) { acPending_ = false; updateAutocomplete(); } update(); render();
        if (showWindowPending_ && window_) { SDL_ShowWindow(window_); showWindowPending_ = false; }  // shown once the first frame is drawn, so it never appears blank
        if (frames < 3) { startupTick("frame done"); ++frames; }
        if (pluginHostStartPending_) {
            pluginHostStartPending_ = false;
            startupTick("plugin host start (background)");
            startPluginsAsync();
        }
    }
    shutdown();
    return 0;
}

static std::string findMonospaceFont() {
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

static void getWindowSizes(SDL_Window* window, int& logicalW, int& logicalH, int& drawableW, int& drawableH) {
    SDL_GetWindowSize(window, &logicalW, &logicalH);
    SDL_GL_GetDrawableSize(window, &drawableW, &drawableH);
    if (logicalW <= 0) logicalW = drawableW;
    if (logicalH <= 0) logicalH = drawableH;
    if (drawableW <= 0) drawableW = logicalW;
    if (drawableH <= 0) drawableH = logicalH;
}

static float getWindowBackingScale(SDL_Window* window) {
    int logicalW = 0, logicalH = 0, drawableW = 0, drawableH = 0;
    getWindowSizes(window, logicalW, logicalH, drawableW, drawableH);
    float sx = logicalW > 0 ? static_cast<float>(drawableW) / static_cast<float>(logicalW) : 1.f;
    float sy = logicalH > 0 ? static_cast<float>(drawableH) / static_cast<float>(logicalH) : 1.f;
    return std::max(1.f, std::max(sx, sy));
}

static void resizeRendererForWindow(SDL_Window* window) {
    int logicalW = 0, logicalH = 0, drawableW = 0, drawableH = 0;
    getWindowSizes(window, logicalW, logicalH, drawableW, drawableH);
    GLRenderer::resize(logicalW, logicalH, drawableW, drawableH);
}

bool Application::init(int argc, char** argv) {
    startupTick("init begin");
    if (argc > 2 && std::string(argv[1]) == "--warm") {
        warmIdle_ = true;
        showWindowPending_ = false;
        try { warmOwnerPid_ = std::stoul(argv[2]); } catch (...) {}
    }
    initPaths();
    static ConsoleBuf coutBuf(consoleBuffer_), cerrBuf(consoleBuffer_);
    static std::streambuf* oldCout = std::cout.rdbuf(&coutBuf);
    static std::streambuf* oldCerr = std::cerr.rdbuf(&cerrBuf);
    (void)oldCout; (void)oldCerr;
    fs::create_directories(paths_.localDir);
    if (!warmIdle_) {
        std::ofstream clearLog(fs::path(paths_.localDir) / "Console.log", std::ios::binary | std::ios::trunc);
    }
    try {
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        fs::create_directories(bridge);
        // Only stale files: another running window (for example one a tab was just dragged out of) may have requests in flight.
        auto cutoff = fs::file_time_type::clock::now() - std::chrono::seconds(5);
        for (auto& entry : fs::directory_iterator(bridge)) {
            if (entry.is_regular_file() && entry.last_write_time() < cutoff) fs::remove(entry.path());
        }
    } catch (...) {}
    consoleBuffer_ += "DPI mode: per-monitor v2\n";
    consoleBuffer_ += std::string("startup, version: ") + MORENO_TEXT_VERSION + " channel: dev\n";
    consoleBuffer_ += "executable: " + paths_.exeDir + "/moreno_text.exe\n";
    consoleBuffer_ += "packages path: " + paths_.packagesDir + "\n";
    consoleBuffer_ += "state path: " + paths_.localDir + "\n";
    // load settings
    {
        std::string userDir = paths_.dataDir + "/Packages/User";
        fs::create_directories(userDir);
        std::string settingsPath = userDir + "/Preferences.sublime-settings";
        auto& settings = SettingsManager::instance();
        if (!fs::exists(settingsPath)) {
            std::string legacyPath = userDir + "/Preferences.moreno-settings";
            if (fs::exists(legacyPath)) settings.load(legacyPath);
        }
        settings.load(settingsPath);
        settings.ensureDefaults();
        if (settings.get<int>("font_defaults_version", 0) < 3) {
            settings.set("font_face", std::string("Consolas"));
            settings.set("font_size", 12);
            settings.set("sidebar_font_size", 12);
            settings.set("tab_font_size", 12);
            settings.set("font_bold", false);
            settings.set("font_defaults_version", 3);
        }
        if (settings.get<int>("indent_defaults_version", 0) < 1) {
            settings.set("tab_size", 2);
            settings.set("indent_defaults_version", 1);
        }
        settings.save();
        tabSize_ = settings.get<int>("tab_size", 2);
        sidebarWidth_ = static_cast<float>(std::clamp(settings.get<int>("sidebar_width", 200), 120, 1600));
        fontSize_ = std::clamp(settings.get<int>("font_size", 16), 8, 48);
        sidebarFontSize_ = std::clamp(settings.get<int>("sidebar_font_size", std::max(7, fontSize_ - 1)), 7, 44);
        tabFontSize_ = std::clamp(settings.get<int>("tab_font_size", 12), 7, 32);
        fontBold_ = settings.get<bool>("font_bold", true);
        useTabs_ = !settings.get<bool>("translate_tabs_to_spaces", true);
        autoPair_ = settings.get<bool>("auto_match_enabled", true);
        scrollPastEnd_ = settings.get<bool>("scroll_past_end", true);
        minimapVisible_ = settings.get<bool>("minimap_visible", true);
        rulers_ = settings.get<std::vector<int>>("rulers", std::vector<int>());
        wrapColumn_ = std::clamp(settings.get<int>("wrap_width", 0), 0, 400);
        loadSpellSetting();
        autoIndent_ = settings.get<bool>("auto_indent", true);
        matchBrackets_ = settings.get<bool>("match_brackets", true);
        matchTags_ = settings.get<bool>("match_tags", true);
        loadCaretSettings();
        matchSelection_ = settings.get<bool>("match_selection", true);
    }
    // load color scheme
    {
        std::string defaultDir = paths_.dataDir + "/Packages/Default";
        fs::create_directories(defaultDir);
        std::string schemePath = defaultDir + "/Moreno Dark.moreno-color-scheme";
        auto& theme = ThemeEngine::instance();
        if (!fs::exists(schemePath)) theme.writeDefault(schemePath);
        theme.load(schemePath);
        loadSavedColorScheme();
    }
    // load keybindings
    {
        std::string defaultDir = paths_.dataDir + "/Packages/Default";
        std::string keymapPath = defaultDir + "/Default (Windows).moreno-keymap";
        auto& kb = KeyBindingManager::instance();
        if (!fs::exists(keymapPath)) kb.writeDefault(keymapPath);
        kb.load(keymapPath);
        // user overrides
        std::string userDir = paths_.dataDir + "/Packages/User";
        std::string userKeymap = userDir + "/Default (Windows).moreno-keymap";
        if (fs::exists(userKeymap)) kb.load(userKeymap);
        kb.addCommandHandler("new_file", [this](){ newBuffer(); });
        kb.addCommandHandler("open_file", [this](){ openFileDialog(); });
        kb.addCommandHandler("save", [this](){ saveFile(); });
        kb.addCommandHandler("save_as", [this](){ saveFileAs(); });
        kb.addCommandHandler("close_file", [this](){ closeCurrentTab(); });
        kb.addCommandHandler("reopen_closed_tab", [this](){ reopenClosedTab(); });
        kb.addCommandHandler("undo", [this](){ doUndo(); });
        kb.addCommandHandler("redo", [this](){ doRedo(); });
        kb.addCommandHandler("cut", [this](){ cutSelectionOrLine(); });
        kb.addCommandHandler("copy", [this](){ copySelectionOrLine(); });
        kb.addCommandHandler("paste", [this](){ pasteClipboard(false); });
        kb.addCommandHandler("paste_and_indent", [this](){ pasteClipboard(true); });
        kb.addCommandHandler("select_all", [this](){ commandSelectAll(); });
        kb.addCommandHandler("find", [this](){ commandFind(); });
        kb.addCommandHandler("replace", [this](){ commandReplace(); });
        kb.addCommandHandler("goto_anything", [this](){ commandGotoAnything(); });
        kb.addCommandHandler("command_palette", [this](){ commandPalette(); });
        kb.addCommandHandler("find_under_expand", [this](){ expandSelectionToWord(); });
        kb.addCommandHandler("select_line", [this](){ expandSelectionToLine(); });
        kb.addCommandHandler("split_selection_into_lines", [this](){ splitSelectionIntoLines(); });
        kb.addCommandHandler("single_selection", [this](){ singleSelection(); });
        kb.addCommandHandler("indent", [this](){ indentSelection(); });
        kb.addCommandHandler("unindent", [this](){ unindentSelection(); });
        kb.addCommandHandler("find_next", [this](){ findNext(); });
        kb.addCommandHandler("find_prev", [this](){ findPrevious(); });
        kb.addCommandHandler("find_all", [this](){ findAllSelect(); });
        kb.addCommandHandler("find_in_files", [this](){ commandFindInFiles(); });
        kb.addCommandHandler("expand_selection_to_brackets", [this](){ expandSelectionToBrackets(); });
        kb.addCommandHandler("expand_selection_to_indentation", [this](){ expandSelectionToIndentation(); });
        kb.addCommandHandler("expand_selection_to_scope", [this](){ expandSelectionToScope(); });
        kb.addCommandHandler("goto_symbol", [this](){ commandGotoSymbol(); });
        kb.addCommandHandler("goto_line", [this](){ commandGotoLine(); });
        kb.addCommandHandler("goto_word", [this](){ commandGotoWord(); });
        kb.addCommandHandler("jump_back", [this](){ jumpBack(); });
        kb.addCommandHandler("jump_forward", [this](){ jumpForward(); });
        kb.addCommandHandler("toggle_tabs", [this](){ toggleTabs(); });
        kb.addCommandHandler("toggle_status_bar", [this](){ toggleStatusBar(); });
        kb.addCommandHandler("toggle_distraction_free", [this](){ toggleDistractionFree(); });
        kb.addCommandHandler("toggle_comment", [this](){ toggleLineComment(); });
        kb.addCommandHandler("toggle_block_comment", [this](){ toggleBlockComment(); });
        kb.addCommandHandler("swap_line_up", [this](){ swapLineUp(); });
        kb.addCommandHandler("swap_line_down", [this](){ swapLineDown(); });
        kb.addCommandHandler("duplicate_line", [this](){ duplicateLine(); });
        kb.addCommandHandler("delete_line", [this](){ deleteLine(); });
        kb.addCommandHandler("join_lines", [this](){ joinLines(); });
        kb.addCommandHandler("upper_case", [this](){ convertCaseUpper(); });
        kb.addCommandHandler("lower_case", [this](){ convertCaseLower(); });
        kb.addCommandHandler("toggle_full_screen", [this](){ toggleFullscreen(); });
        kb.addCommandHandler("toggle_word_wrap", [this](){ toggleWordWrap(); });
        kb.addCommandHandler("toggle_bookmark", [this](){ toggleBookmark(); });
        kb.addCommandHandler("next_bookmark", [this](){ nextBookmark(); });
        kb.addCommandHandler("prev_bookmark", [this](){ prevBookmark(); });
        kb.addCommandHandler("clear_bookmarks", [this](){ clearBookmarks(); });
        kb.addCommandHandler("toggle_side_bar", [this](){ toggleSidebar(); });
        registerCommandHandlers();
        loadKeymaps();
    }
    {   // real .sublime-syntax files from the packages folders and settings, loaded in the background
        std::vector<std::string> dirs = {paths_.dataDir + "/Packages", paths_.dataDir + "/Installed Packages", paths_.cacheDir + "/Installed Packages", paths_.installedPackagesDir};
        for (auto& extra : SettingsManager::instance().get<std::vector<std::string>>("syntax_paths", std::vector<std::string>())) dirs.push_back(extra);
        dirs.push_back(paths_.exeDir + "/Syntaxes");   // the syntaxes that ship with the editor load last, so any of your own with the same extension win
        std::thread([dirs] { SyntaxLibrary::shared().loadPaths(dirs); SyntaxLibrary::shared().setReady(); }).detach();
    }
    startupTick("settings, keymaps loaded");
    bool detachedLaunch = argc > 2 && std::string(argv[1]) == "--detached-tab";
    (void)detachedLaunch;
    PluginHost::setIgnoredPackages(SettingsManager::instance().get<std::vector<std::string>>("ignored_packages", std::vector<std::string>()));
    pluginHostStartPending_ = !warmIdle_;  // started in the background after the first frame
    selections_.emplace_back(0);
    TabBuffer initTab; initTab.fileName = "untitled"; initTab.selections.emplace_back(0);
    tabs_.push_back(std::move(initTab));
#ifdef SDL_HINT_WINDOWS_DPI_AWARENESS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
#ifdef SDL_HINT_VIDEO_HIGHDPI_DISABLED
    SDL_SetHint(SDL_HINT_VIDEO_HIGHDPI_DISABLED, "0");
#endif
#ifdef SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");   // the click that focuses a window (or a popup menu) must still reach it
#endif
    startupTick("before SDL_Init");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) { std::cerr << "SDL_Init: " << SDL_GetError() << std::endl; return false; }
    startupTick("SDL_Init done");
    sidebarResizeCursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEWE);
    textCursor_ = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_IBEAM);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
#ifdef __APPLE__
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    int initialX = SDL_WINDOWPOS_CENTERED, initialY = SDL_WINDOWPOS_CENTERED, initialW = 1280, initialH = 720;
    bool explicitPosition = false;
#ifdef _WIN32
    for (int i = 3; i + 2 < argc; ++i) if (std::string(argv[i]) == "--position") {
        try {
            int mouseX = std::stoi(argv[i + 1]), mouseY = std::stoi(argv[i + 2]);
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoA(MonitorFromPoint(POINT{mouseX, mouseY}, MONITOR_DEFAULTTONEAREST), &monitor);
            initialX = std::clamp(mouseX - 140, (int)monitor.rcWork.left, std::max((int)monitor.rcWork.left, (int)monitor.rcWork.right - 400));
            initialY = std::clamp(mouseY - 20, (int)monitor.rcWork.top, std::max((int)monitor.rcWork.top, (int)monitor.rcWork.bottom - 220));
            explicitPosition = true;
        } catch (...) {}
        break;
    }
#endif
    if (!explicitPosition) {
        auto& settings = SettingsManager::instance();
        int savedX = settings.get<int>("window_x", SDL_WINDOWPOS_CENTERED), savedY = settings.get<int>("window_y", SDL_WINDOWPOS_CENTERED);
        int savedW = settings.get<int>("window_width", initialW), savedH = settings.get<int>("window_height", initialH);
        if (savedW >= 400 && savedH >= 300 && savedX != SDL_WINDOWPOS_CENTERED && savedY != SDL_WINDOWPOS_CENTERED) {
            bool visible = false;
            for (int display = 0; display < SDL_GetNumVideoDisplays(); ++display) {
                SDL_Rect bounds{};
                if (SDL_GetDisplayUsableBounds(display, &bounds) == 0 && savedX + savedW > bounds.x + 80 && savedX < bounds.x + bounds.w - 80 && savedY + savedH > bounds.y + 80 && savedY < bounds.y + bounds.h - 80) { visible = true; break; }
            }
            if (visible) { initialX = savedX; initialY = savedY; initialW = savedW; initialH = savedH; }
        }
    }
    window_ = SDL_CreateWindow("Moreno Text", initialX, initialY,
        initialW, initialH, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_BORDERLESS);
    if (!window_) { fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError()); return false; }
    startupTick("SDL_CreateWindow done");
    SDL_SetWindowResizable(window_, SDL_TRUE);
    SDL_SetWindowMinimumSize(window_, 400, 300);
    glContext_ = SDL_GL_CreateContext(window_);
    if (!glContext_) { fprintf(stderr, "GL context: %s\n", SDL_GetError()); return false; }
    SDL_GL_MakeCurrent(window_, glContext_);
    SDL_GL_SetSwapInterval(1);
    glewExperimental = GL_TRUE;
    if (GLenum err = glewInit(); err != GLEW_OK) { fprintf(stderr, "glewInit: %s\n", glewGetErrorString(err)); return false; }
    startupTick("GL context + glew done");
    int w = 0, h = 0, drawableW = 0, drawableH = 0;
    getWindowSizes(window_, w, h, drawableW, drawableH);
    if (!GLRenderer::init(w, h, drawableW, drawableH)) return false;
    startupTick("GLRenderer::init done");
    std::string fontPath = findMonospaceFont();
    if (fontPath.empty() || !fontAtlas().init(fontPath, fontSize_, getWindowBackingScale(window_), fontBold_) || !uiFontAtlas().init(fontPath, 14, getWindowBackingScale(window_), fontBold_)) { fprintf(stderr, "Font init failed\n"); return false; }
    startupTick("font atlases done");
    titlebar_ = new Titlebar(); titlebar_->init(w);
    gutter_ = new Gutter();
    minimap_ = new Minimap();
    statusbar_ = new StatusBar();
    syntax_ = new SyntaxHighlighter();
    startupTick("UI objects done");
    fs::create_directories(paths_.localDir);
    loadRecentFiles();
    // window icon
    std::string iconPath = (fs::path(paths_.exeDir) / "Assets" / "moreno_text.ico").string();
    if (!fs::exists(iconPath)) iconPath = (fs::path(paths_.exeDir) / ".." / "Assets" / "moreno_text.ico").string();
    if (fs::exists(iconPath)) {
        SDL_RWops* rw = SDL_RWFromFile(iconPath.c_str(), "rb");
        if (rw) { SDL_Surface* icon = SDL_LoadBMP_RW(rw, 1); if (icon) { SDL_SetWindowIcon(window_, icon); SDL_FreeSurface(icon); } }
    }
    SDL_SetWindowHitTest(window_, hitTestCallback, this);
    SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
#ifdef _WIN32
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
#endif
    SDL_SysWMinfo wmInfo; SDL_VERSION(&wmInfo.version);
    if (SDL_GetWindowWMInfo(window_, &wmInfo)) {
#ifdef _WIN32
        nativeWindowHandle_ = reinterpret_cast<void*>(wmInfo.info.win.window);
        SetPropA(wmInfo.info.win.window, MorenoWindowPropName, reinterpret_cast<HANDLE>(1));
        Platform::setRoundedCorners(nativeWindowHandle_, 8);
#endif
    }
    SDL_StartTextInput();
    startupTick("window created");
    if (warmIdle_) {
        // spare window: stays empty and hidden until a tab is handed over
    } else if (detachedLaunch && fs::exists(argv[2])) {
        tabs_.clear();
        selections_.clear();
        try {
            std::ifstream in(argv[2], std::ios::binary);
            nlohmann::json data;
            in >> data;
            in.close();
            tabs_.push_back(tabFromDetachedJson(data));
            activeTab_ = 0;
            loadTab(0);
            std::error_code ec;
            fs::remove(argv[2], ec);
        } catch (...) {
            newBuffer();
        }
    } else if (argc > 1 && argv[1][0] != '-' && fs::is_directory(argv[1])) {   // `moreno_text some\folder` opens it in the sidebar, like `subl folder`
        tabs_.clear();
        selections_.clear();
        newBuffer();
        std::error_code ec;
        loadFolder(fs::absolute(argv[1], ec).string());
        sidebarVisible_ = true;
    } else if (argc > 1 && fs::exists(argv[1])) {
        // opening a file from outside keeps the previous session's tabs, as Sublime does
        if (!loadSession()) { tabs_.clear(); selections_.clear(); }
        openFile(argv[1]);
    }
    else if (!loadSession()) newBuffer();
    startupTick("init done");
    if (warmIdle_) markWarmReady();
    return true;
}

void Application::initPaths() {
#ifdef _WIN32
    wchar_t ep[MAX_PATH]; GetModuleFileNameW(nullptr, ep, MAX_PATH);
    paths_.exeDir = fs::path(ep).parent_path().string();
#elif __APPLE__
    char ep[PATH_MAX] = {};
    uint32_t size = sizeof(ep);
    if (_NSGetExecutablePath(ep, &size) == 0) paths_.exeDir = fs::weakly_canonical(ep).parent_path().string();
    else paths_.exeDir = fs::current_path().string();
#else
    char ep[4096] = {};
    ssize_t len = readlink("/proc/self/exe", ep, sizeof(ep) - 1);
    if (len > 0) { ep[len] = '\0'; paths_.exeDir = fs::path(ep).parent_path().string(); }
    else paths_.exeDir = fs::current_path().string();
#endif
    fs::path base(paths_.exeDir), dp = base / "Data";
    if (fs::exists(dp)) {
        paths_.portable = true; paths_.dataDir = dp.string();
        paths_.packagesDir = (dp / "Packages").string(); paths_.installedPackagesDir = (dp / "Installed Packages").string();
        paths_.cacheDir = (dp / "Cache").string(); paths_.localDir = (dp / "Local").string();
        paths_.libDir = (dp / "Lib").string(); paths_.backupDir = (dp / "Backup").string();
    } else {
        std::string ch;
#ifdef _WIN32
        ch = std::getenv("APPDATA");
#elif __APPLE__
        ch = std::string(std::getenv("HOME")) + "/Library/Application Support";
#else
        const char* xdg = std::getenv("XDG_CONFIG_HOME"); ch = xdg ? xdg : std::string(std::getenv("HOME")) + "/.config";
#endif
        fs::path p(ch); paths_.dataDir = (p / "Moreno Text").string();
        paths_.packagesDir = (p / "Moreno Text" / "Packages").string(); paths_.installedPackagesDir = (p / "Moreno Text" / "Installed Packages").string();
        paths_.cacheDir = (p / "Moreno Text" / "Cache").string(); paths_.localDir = (p / "Moreno Text" / "Local").string();
        paths_.libDir = (p / "Moreno Text" / "Lib").string(); paths_.backupDir = (p / "Moreno Text" / "Backup").string();
    }
}

// ── buffer helpers ──

void Application::loadRecentFiles() {
    recentFiles_.clear();
    std::ifstream f(fs::path(paths_.localDir) / "recent_files.json");
    if (!f) return;
    try {
        auto data = nlohmann::json::parse(f);
        if (!data.is_array()) return;
        for (auto& item : data) {
            if (!item.is_string()) continue;
            std::string path = item.get<std::string>();
            if (path.empty() || !fs::exists(path)) continue;
            if (std::find(recentFiles_.begin(), recentFiles_.end(), path) == recentFiles_.end()) recentFiles_.push_back(path);
            if (recentFiles_.size() >= 10) break;
        }
    } catch (...) {}
}

void Application::saveRecentFiles() const {
    if (warmIdle_) return;
    try {
        fs::create_directories(paths_.localDir);
        nlohmann::json data = nlohmann::json::array();
        for (auto& path : recentFiles_) data.push_back(path);
        std::ofstream f(fs::path(paths_.localDir) / "recent_files.json", std::ios::binary);
        if (f) f << data.dump(2);
    } catch (...) {}
}

void Application::rememberRecentFile(const std::string& path) {
    if (path.empty()) return;
    std::string absPath;
    try { absPath = fs::absolute(path).string(); } catch (...) { absPath = path; }
    recentFiles_.erase(std::remove(recentFiles_.begin(), recentFiles_.end(), absPath), recentFiles_.end());
    recentFiles_.insert(recentFiles_.begin(), absPath);
    if (recentFiles_.size() > 10) recentFiles_.resize(10);
    saveRecentFiles();
}

void Application::openRecentFile(size_t index) {
    if (index >= recentFiles_.size()) return;
    std::string path = recentFiles_[index];
    if (!fs::exists(path)) {
        recentFiles_.erase(recentFiles_.begin() + index);
        saveRecentFiles();
        return;
    }
    openFile(path);
}

bool Application::loadSession() {
    std::ifstream f(fs::path(paths_.localDir) / "session.json");
    if (!f) return false;
    try {
        auto data = nlohmann::json::parse(f);
        if (!data.is_object() || !data.contains("tabs") || !data["tabs"].is_array()) return false;
        tabs_.clear();
        size_t restoreActive = data.value("active_tab", 0);
        for (auto& item : data["tabs"]) {
            if (!item.is_object()) continue;
            std::string path = item.value("path", "");
            std::string hotName = item.value("hot", "");
            if (!hotName.empty() && fs::path(hotName).filename() == fs::path(hotName)) {
                std::ifstream hf(fs::path(paths_.localDir) / "hot" / hotName, std::ios::binary);
                if (hf) {
                    std::ostringstream hs; hs << hf.rdbuf();
                    TabBuffer tab;
                    tab.text = hs.str();
                    tab.filePath = path;
                    tab.fileName = path.empty() ? item.value("name", "untitled") : fs::path(path).filename().string();
                    tab.dirty = true;
                    tab.manualSyntaxName = item.value("manualSyntax", "");
                    tab.scrollY = item.value("scrollY", 0.f);
                    size_t cur = std::min<size_t>(item.value("cursor", 0ull), tab.text.size());
                    size_t anc = std::min<size_t>(item.value("anchor", cur), tab.text.size());
                    tab.selections.emplace_back(cur); tab.selections[0].anchor = anc;
                    if (item.contains("folds") && item["folds"].is_array())
                        for (auto& r : item["folds"]) if (r.is_array() && r.size() == 2) tab.foldedRegions.insert({r[0].get<int>(), r[1].get<int>()});
                    tab.savedHash = std::hash<std::string>{}(tab.text);
                    readUndoStore(tab, path.empty() ? (fs::path(paths_.localDir) / "hot" / (hotName + ".undo")).string() : undoStoreFile(path));
                    tabs_.push_back(std::move(tab));
                    if (!path.empty()) rememberRecentFile(path);
                    continue;
                }
            }
            if (path.empty() || !fs::exists(path)) continue;
            std::ifstream tf(path, std::ios::binary);
            if (!tf) continue;
            uintmax_t fileSize = 0;
            try { fileSize = fs::file_size(path); } catch (...) {}
            constexpr uintmax_t guardedLoadLimit = 16ull * 1024ull * 1024ull;
            std::string text;
            size_t guardedTotalLines = 0;
            uint64_t windowStartByte = 0;
            uint64_t windowEndByte = 0;
            std::shared_ptr<FileBackedBuffer> largeBuffer;
            if (fileSize > guardedLoadLimit) {
                largeBuffer = std::make_shared<FileBackedBuffer>();
                if (!largeBuffer->open(path)) continue;
                guardedTotalLines = largeBuffer->lineCount();
                text = readLargeFileWindow(*largeBuffer, 0, 64ull * 1024ull * 1024ull, windowStartByte, windowEndByte);
            } else {
                std::ostringstream ss; ss << tf.rdbuf(); text = ss.str();
            }
            TabBuffer tab;
            tab.binaryView = isBinaryData(text);
            tab.text = tab.binaryView ? binaryHexText(text) : std::move(text);
            tab.filePath = path;
            tab.fileName = fs::path(path).filename().string();
            tab.largeFileGuarded = fileSize > guardedLoadLimit;
            tab.largeFileSize = fileSize;
            tab.largeFileTotalLines = guardedTotalLines;
            tab.largeFileWindowStartByte = windowStartByte;
            tab.largeFileWindowEndByte = windowEndByte;
            tab.largeFileBuffer = std::move(largeBuffer);
            tab.manualSyntaxName = item.value("manualSyntax", "");
            tab.scrollY = item.value("scrollY", 0.f);
            size_t cursor = item.value("cursor", 0ull);
            if (cursor > tab.text.size()) cursor = tab.text.size();
            tab.selections.emplace_back(cursor);
            tab.selections[0].anchor = std::min<size_t>(item.value("anchor", cursor), tab.text.size());
            if (item.contains("folds") && item["folds"].is_array())
                for (auto& r : item["folds"]) if (r.is_array() && r.size() == 2) tab.foldedRegions.insert({r[0].get<int>(), r[1].get<int>()});
            tab.savedHash = std::hash<std::string>{}(tab.text);
            if (!tab.binaryView && !tab.largeFileGuarded) readUndoStore(tab, undoStoreFile(path));
            tabs_.push_back(std::move(tab));
            rememberRecentFile(path);
        }
        if (tabs_.empty()) return false;
        if (restoreActive >= tabs_.size()) restoreActive = tabs_.size() - 1;
        loadTab(restoreActive);
        std::string root = data.value("sidebar_root", "");
        if (!root.empty() && fs::exists(root)) loadFolder(root);
        if (data.contains("extra_folders") && data["extra_folders"].is_array())
            for (auto& extra : data["extra_folders"]) if (extra.is_string()) addFolderToProject(extra.get<std::string>());
        return true;
    } catch (...) {
        return false;
    }
}

void Application::saveSession(bool keepHot) {
    if (warmIdle_ || noSession_) return;
    saveCurrentTab();
    try {
        fs::create_directories(paths_.localDir);
        nlohmann::json data;
        data["active_tab"] = 0;
        if (!sidebarRoot_.empty()) data["sidebar_root"] = sidebarRoot_;
        if (!extraFolders_.empty()) { data["extra_folders"] = nlohmann::json::array(); for (auto& extra : extraFolders_) data["extra_folders"].push_back(extra.path); }
        data["tabs"] = nlohmann::json::array();
        // hot exit: unsaved edits and untitled buffers are kept beside the session and restored on launch
        fs::path hotDir = fs::path(paths_.localDir) / "hot";
        std::error_code hotEc;
        if (keepHot) { fs::remove_all(hotDir, hotEc); fs::create_directories(hotDir, hotEc); }
        for (size_t i = 0; i < tabs_.size(); ++i) {
            auto& tab = tabs_[i];
            if (tab.pluginOwned || tab.filePath.rfind("plugin://view/", 0) == 0) continue;
            if (tab.preview && tab.filePath.empty()) continue;
            constexpr size_t hotLimit = 8u * 1024u * 1024u;
            bool plain = !tab.binaryView && !tab.largeFileGuarded;
            bool wantsHot = keepHot && plain && !tab.preview && (tab.dirty || tab.filePath.empty()) && tab.text.size() <= hotLimit;
            if (tab.filePath.empty() && !(wantsHot && !tab.text.empty())) continue;
            nlohmann::json item;
            item["path"] = tab.filePath;
            item["scrollY"] = tab.scrollY;
            item["cursor"] = tab.selections.empty() ? 0 : tab.selections[0].cursor;
            item["anchor"] = tab.selections.empty() ? 0 : tab.selections[0].anchor;
            if (!tab.manualSyntaxName.empty()) item["manualSyntax"] = tab.manualSyntaxName;
            if (!tab.foldedRegions.empty()) {
                item["folds"] = nlohmann::json::array();
                for (auto& r : tab.foldedRegions) item["folds"].push_back({r.first, r.second});
            }
            if (wantsHot) {
                std::string hotName = "tab" + std::to_string(data["tabs"].size()) + ".txt";
                std::ofstream hf(hotDir / hotName, std::ios::binary);
                if (hf) { hf << tab.text; item["hot"] = hotName; item["name"] = tab.fileName; }
            }
            if (keepHot && plain && !tab.preview) {
                if (!tab.filePath.empty()) writeUndoStore(tab, undoStoreFile(tab.filePath));
                else if (item.contains("hot")) writeUndoStore(tab, (hotDir / (item["hot"].get<std::string>() + ".undo")).string());
            }
            if (i == activeTab_) data["active_tab"] = data["tabs"].size();
            data["tabs"].push_back(item);
        }
        std::ofstream f(fs::path(paths_.localDir) / "session.json", std::ios::binary);
        if (f) f << data.dump(2);
    } catch (...) {}
}

void Application::rebuildLineIndex() const {
    if (!lineIndexDirty_ && lineIndexSize_ == textBuffer.size()) return;
    lineStarts_.clear();
    lineStarts_.push_back(0);
    size_t pos = 0;
    while ((pos = textBuffer.find('\n', pos)) != std::string::npos) {
        ++pos;
        lineStarts_.push_back(pos);
    }
    lineIndexDirty_ = false;
    lineIndexSize_ = textBuffer.size();
}

size_t Application::lineStart(size_t pos) const { if (pos == 0) return 0; size_t p = textBuffer.rfind('\n', pos - 1); return p == std::string::npos ? 0 : p + 1; }
size_t Application::lineEnd(size_t pos) const {
    size_t p = textBuffer.find('\n', pos);
    size_t end = p == std::string::npos ? textBuffer.size() : p;
    return (end > 0 && textBuffer[end - 1] == '\r') ? end - 1 : end;
}
size_t Application::lineStartForLine(size_t line) const {
    rebuildLineIndex();
    if (largeFileGuarded_) {
        if (line < largeFileWindowFirstLine_) return 0;
        line -= largeFileWindowFirstLine_;
    }
    if (line >= lineStarts_.size()) return textBuffer.size();
    return lineStarts_[line];
}
size_t Application::lineOfPos(size_t pos) const {
    rebuildLineIndex();
    pos = std::min(pos, textBuffer.size());
    auto it = std::upper_bound(lineStarts_.begin(), lineStarts_.end(), pos);
    size_t localLine = it == lineStarts_.begin() ? 0 : static_cast<size_t>((it - lineStarts_.begin()) - 1);
    return largeFileGuarded_ ? largeFileWindowFirstLine_ + localLine : localLine;
}
size_t Application::totalLines() const {
    rebuildLineIndex();
    if (largeFileGuarded_ && largeFileTotalLines_ > lineStarts_.size()) return largeFileTotalLines_;
    return std::max<size_t>(1, lineStarts_.size());
}
size_t Application::colOfPos(size_t pos) const { size_t ls = lineStart(pos); return pos - ls; }

void Application::ensureLargeFileWindowForLine(size_t line) {
    if (!largeFileGuarded_ || !largeFileBuffer_ || dirty_) return;
    rebuildLineIndex();
    size_t loadedLines = std::max<size_t>(1, lineStarts_.size());
    size_t windowEndLine = largeFileWindowFirstLine_ + loadedLines;
    if (line >= largeFileWindowFirstLine_ && line + 128 < windowEndLine) return;

    size_t startLine = line > 256 ? line - 256 : 0;
    uint64_t startByte = 0;
    uint64_t endByte = 0;
    std::string windowText = readLargeFileWindow(*largeFileBuffer_, startLine, 64ull * 1024ull * 1024ull, startByte, endByte);
    if (windowText.empty() && largeFileBuffer_->fileSize() > 0) return;

    textBuffer = std::move(windowText);
    largeFileWindowFirstLine_ = startLine;
    largeFileWindowStartByte_ = startByte;
    largeFileWindowEndByte_ = endByte;
    invalidateLineIndex();
    selections_.clear();
    selections_.emplace_back(0);
    scrollX_ = 0.f;
    maxLineWidthDirty_ = true;
    syntaxDirty_ = true;
    indentsDirty_ = true;
    if (activeTab_ < tabs_.size()) {
        tabs_[activeTab_].text = textBuffer;
        tabs_[activeTab_].largeFileWindowFirstLine = largeFileWindowFirstLine_;
        tabs_[activeTab_].largeFileWindowStartByte = largeFileWindowStartByte_;
        tabs_[activeTab_].largeFileWindowEndByte = largeFileWindowEndByte_;
    }
}

void Application::insertText(const std::string& text) {
    if (binaryView_) return;
    if (selections_.size() > 1) { insertTextMulti(text, false); return; }
    pushUndo();
    size_t oldPos = selections_[0].cursor;
    if (selections_[0].hasSelection()) deleteSelection();
    size_t pos = selections_[0].cursor;
    size_t startRow = lineOfPos(pos), startCol = pos - lineStart(pos);
    textBuffer.insert(pos, text);
    invalidateLineIndex();
    size_t newPos = pos + text.size();
    size_t newEndRow = lineOfPos(newPos), newEndCol = newPos - lineStart(newPos);
    syntax_->notifyEdit(pos, pos, newPos, startRow, startCol, startRow, startCol, newEndRow, newEndCol);
    selections_[0].anchor = selections_[0].cursor = newPos;
    desiredCursorX_ = -1.f; dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
    // trigger autocomplete
    size_t wStart = pos;
    while (wStart > 0 && (isalnum(textBuffer[wStart-1]) || textBuffer[wStart-1] == '_')) --wStart;
    acPrefix_ = textBuffer.substr(wStart, newPos - wStart);
    acPrefixStart_ = wStart;
    {   // the prefix is only the word run ending at the caret, so "names." leaves an empty prefix after the dot
        size_t s = newPos;
        while (s > wStart && (isalnum(static_cast<unsigned char>(textBuffer[s-1])) || textBuffer[s-1] == '_')) --s;
        if (s != wStart) { acPrefix_ = textBuffer.substr(s, newPos - s); acPrefixStart_ = s; }
    }
    if (acDelayMs_ > 0) { acActive_ = false; acDueAt_ = SDL_GetTicks() + (Uint32)acDelayMs_; acPending_ = true; }
    else updateAutocomplete();
}
void Application::insertAtCursor(const std::string& text) { insertText(text); }
void Application::deleteSelection() {
    if (binaryView_) return;
    if (!selections_[0].hasSelection()) return;
    size_t a = selections_[0].min(), b = selections_[0].max();
    size_t startRow = lineOfPos(a), startCol = a - lineStart(a);
    size_t oldEndRow = lineOfPos(b), oldEndCol = b - lineStart(b);
    textBuffer.erase(a, b - a);
    invalidateLineIndex();
    syntax_->notifyEdit(a, b, a, startRow, startCol, oldEndRow, oldEndCol, startRow, startCol);
    selections_[0].anchor = selections_[0].cursor = a;
    dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
}

std::string Application::selectedTextOrLine() const {
    if (selections_.size() > 1) {
        std::vector<SelRange> ordered = selections_;
        std::sort(ordered.begin(), ordered.end(), [](const SelRange& a, const SelRange& b) { return a.min() < b.min(); });
        std::string joined;
        bool any = false;
        for (auto& r : ordered) {
            if (!r.hasSelection()) continue;
            if (any) joined += '\n';
            joined += textBuffer.substr(r.min(), r.max() - r.min());
            any = true;
        }
        if (any) return joined;
    }
    if (!selections_.empty() && selections_[0].hasSelection()) {
        size_t a = selections_[0].min(), b = selections_[0].max();
        return textBuffer.substr(a, b - a);
    }
    size_t ls = lineStart(selections_[0].cursor), le = lineEnd(selections_[0].cursor);
    if (le < textBuffer.size()) ++le;
    return textBuffer.substr(ls, le - ls);
}

bool Application::anySelection() const {
    for (auto& s : selections_) if (s.hasSelection()) return true;
    return false;
}

void Application::copySelectionOrLine() {
    if (!copyEmpty_ && !anySelection()) return;
    std::string text = selectedTextOrLine();
    if (!text.empty()) { SDL_SetClipboardText(text.c_str()); rememberClipboardText(text); }
}

void Application::cutSelectionOrLine() {
    if (binaryView_) return;
    if (!copyEmpty_ && !anySelection()) return;
    copySelectionOrLine();
    if (selections_.size() > 1) { bool any = false; for (auto& s : selections_) any = any || s.hasSelection(); if (any) { deleteMulti(false); return; } }
    pushUndo();
    if (selections_[0].hasSelection()) deleteSelection();
    else {
        size_t ls = lineStart(selections_[0].cursor), le = lineEnd(selections_[0].cursor);
        if (le < textBuffer.size()) ++le;
        textBuffer.erase(ls, le - ls);
        invalidateLineIndex();
        selections_[0].anchor = selections_[0].cursor = ls < textBuffer.size() ? ls : textBuffer.size();
        dirty_ = true;
    }
}

void Application::pasteClipboard(bool andIndent) {
    if (binaryView_) return;
    char* clip = SDL_GetClipboardText();
    if (!clip) return;
    std::string text(clip);
    SDL_free(clip);
    if (text.empty()) return;
    if (selections_.size() > 1 && !andIndent) { insertTextMulti(text, true); return; }
    if (andIndent) {
        size_t ls = lineStart(selections_[0].cursor);
        std::string indent;
        while (ls + indent.size() < textBuffer.size() && (textBuffer[ls + indent.size()] == ' ' || textBuffer[ls + indent.size()] == '\t')) indent += textBuffer[ls + indent.size()];
        std::string adjusted; adjusted.reserve(text.size() + indent.size() * 4);
        for (size_t i = 0; i < text.size(); ++i) {
            adjusted += text[i];
            if (text[i] == '\n' && i + 1 < text.size()) adjusted += indent;
        }
        text = std::move(adjusted);
    }
    insertText(text);
}

void Application::ensureCursorVisible() {
    size_t curLine = lineOfPos(selections_[0].cursor);
    int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
    float tbH = titlebar_->height() + tabBarH_;
    float lineStep = fontAtlas().lineHeight();
    float textOriginY = tbH + fontAtlas().ascent() + 5.0f;
    float sbH = statusbar_->height();
    float findPanelH = find_.active ? (find_.replaceActive ? 62.f : 30.f) : 0.f;
    float sidebarOffset = sidebarVisible_ ? sidebarWidth_ : 0.f;
    size_t groupCount = std::max<size_t>(1, editorGroups_.size());
    float groupAreaW = std::max(1.f, (float)ww - sidebarOffset);
    size_t gridCols = 1, gridRows = 1;
    layoutGrid(groupCount, gridCols, gridRows);
    float groupW = gridCols > 1 ? groupAreaW / (float)gridCols : groupAreaW;
    {   // rows: this pane's top and bottom, not the window's
        PaneRect pane = paneRectFor(std::min(activeGroup_, groupCount - 1), groupCount, sidebarOffset, (float)ww, tbH, (float)wh - sbH);
        float realBottom = (float)wh - sbH;
        tbH = pane.t; sbH = (float)wh - pane.b;
        textOriginY = tbH + fontAtlas().ascent() + 5.0f;
        if (pane.b < realBottom - 0.5f) findPanelH = 0.f;
    }
    bool drawMinimap = minimapVisible_ && groupW > 260.f;
    float mmW = drawMinimap ? std::min(minimap_->width(), std::max(0.f, groupW * 0.18f)) : 0.f;
    float editorLeft = sidebarOffset + gutter_->width() + 8.f;
    float editorRight = sidebarOffset + groupW - mmW - (drawMinimap ? 0.f : 10.f);
    float editorW = editorRight - editorLeft;
    computeMaxLineWidth();
    float hScrollbarH = (!wordWrap_ && editorW > 0.f && maxLineWidth_ > editorW) ? 12.f : 0.f;
    float visibleBottom = (float)wh - sbH - findPanelH - hScrollbarH;
    if (!wordWrap_ && editorW > 0.f) {
        size_t ls = lineStartForLine(curLine), cur = std::min(selections_[0].cursor, textBuffer.size());
        float cx = cur > ls ? fontAtlas().measureText(std::string_view(textBuffer.data() + ls, cur - ls)) : 0.f;
        float pad = 24.f;
        if (cx < scrollX_ + pad) scrollX_ = std::max(0.f, cx - pad * 3.f);
        else if (cx > scrollX_ + editorW - pad) scrollX_ = cx - editorW + pad * 3.f;
        float maxScrollX = std::max(0.f, maxLineWidth_ - editorW);
        if (scrollX_ > maxScrollX) scrollX_ = maxScrollX;
        if (scrollX_ < 0.f) scrollX_ = 0.f;
    }
    float cursorY = textOriginY + curLine * lineStep - scrollY_;
    float ctxPad = std::min((float)scrollContextLines_ * lineStep, std::max(0.f, (visibleBottom - textOriginY) / 2.f - lineStep));
    if (cursorY - ctxPad < textOriginY) scrollY_ -= (textOriginY - (cursorY - ctxPad));
    else if (cursorY + lineStep + ctxPad > visibleBottom) scrollY_ += (cursorY + lineStep + ctxPad - visibleBottom);
    float viewH = std::max(1.f, visibleBottom - textOriginY);
    float contentH = (float)totalLines() * lineStep;
    float scrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
    float maxScroll = contentH + scrollPad > viewH ? contentH + scrollPad - viewH : 0.f;
    if (scrollY_ > maxScroll) scrollY_ = maxScroll;
    if (scrollY_ < 0) scrollY_ = 0;
}

void Application::loadCaretSettings() {
    auto& settings = SettingsManager::instance();
    caretStyle_ = settings.get<std::string>("caret_style", "smooth");
    caretWide_ = settings.get<bool>("wide_caret", false);
    caretBlock_ = settings.get<bool>("block_caret", false);
    caretBlinkMs_ = std::clamp(settings.get<int>("caret_blink_interval", 500), 50, 5000);
    hidePointerTyping_ = settings.get<bool>("hide_pointer_while_typing", false);
    selBorder_ = settings.get<bool>("selection_border", false);
    fadeFold_ = settings.get<bool>("fade_fold_buttons", true);
    autoCompleteOn_ = settings.get<bool>("auto_complete", true);
    acDelayMs_ = std::max(0, settings.get<int>("auto_complete_delay", 0));
    fontAtlas().setLinePadding(static_cast<float>(settings.get<int>("line_padding_top", 0) + settings.get<int>("line_padding_bottom", 0)));
    copyEmpty_ = settings.get<bool>("copy_with_empty_selection", true);
    moveToLimit_ = settings.get<bool>("move_to_limit_on_up_down", false);
    relNums_ = settings.get<bool>("relative_line_numbers", false);
    scrollContextLines_ = std::clamp(settings.get<int>("scroll_context_lines", 0), 0, 50);
}

// Dragging a selection past the edge of the text keeps scrolling, even while the mouse is held still.
void Application::autoScrollSelectionDrag() {
    if (!selecting_ || boxSelActive_ || binaryView_ || selections_.empty()) return;
    int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
    float top = titlebar_->height() + tabBarH_, bottom = (float)wh - statusbar_->height();
    float left = (sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width() + 8.f, right = (float)ww - (minimapVisible_ ? minimap_->width() : 10.f);
    float mx = (float)mouseX_, my = (float)mouseY_;
    float dy = my < top ? my - top : (my > bottom ? my - bottom : 0.f);
    float dx = mx < left ? mx - left : (mx > right ? mx - right : 0.f);
    if (dy == 0.f && dx == 0.f) return;
    float lineStep = fontAtlas().lineHeight();
    float maxY = std::max(0.f, (float)totalLines() * lineStep - (bottom - top) + (scrollPastEnd_ ? lineStep * 5.f : 0.f));
    scrollY_ = std::clamp(scrollY_ + dy * 0.25f, 0.f, maxY);
    if (!wordWrap_) {
        computeMaxLineWidth();
        scrollX_ = std::clamp(scrollX_ + dx * 0.25f, 0.f, std::max(0.f, maxLineWidth_ - (right - left)));
    }
    size_t pos = textPosAtMouse(std::clamp(mx, left, right - 1.f), std::clamp(my, top, bottom - 1.f));
    if (clickUnit_ == 1) selections_[0].cursor = pos;
    else if (pos < clickLo_) { selections_[0].anchor = clickHi_; selections_[0].cursor = pos; }
    else { selections_[0].anchor = clickLo_; selections_[0].cursor = std::max(pos, clickHi_); }
}

void Application::moveActiveTab(int delta) {
    if (activeTab_ >= tabs_.size()) return;
    long target = (long)activeTab_ + delta;
    if (target < 0 || target >= (long)tabs_.size()) return;
    size_t a = activeTab_, b = (size_t)target;
    std::swap(tabs_[a], tabs_[b]);
    for (auto& g : editorGroups_) { if (g.tab == a) g.tab = b; else if (g.tab == b) g.tab = a; }
    selectedTabs_.clear();
    activeTab_ = b;
    tabScrollEnsured_ = (size_t)-1;   // scroll the strip to the tab's new place
}

size_t Application::textPosAtMouse(float mx, float my) {
    int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
    float tbH = titlebar_->height() + tabBarH_;
    float textX = (sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width() + 8.f;
    float lineStep = fontAtlas().lineHeight();
    float clickY = my + scrollY_ - (tbH + fontAtlas().ascent() + 5.0f);
    size_t line = clickY > 0.f ? (size_t)std::floor(clickY / lineStep) : 0;
    if (line >= totalLines()) line = totalLines() - 1;
    size_t ls = lineStartForLine(line), le = lineEnd(ls);
    return ls + byteOffsetForRenderedX(fontAtlas(), std::string_view(textBuffer.data() + ls, le - ls), mx - textX + scrollX_);
}

void Application::findAllMatches() {
    find_.matches.clear(); find_.currentMatch = 0;
    if (find_.query.empty()) return;
    if (find_.regex) {
        try {
            std::regex re(find_.query, find_.caseSensitive ? std::regex::ECMAScript : (std::regex::ECMAScript | std::regex::icase));
            for (auto it = std::sregex_iterator(textBuffer.begin(), textBuffer.end(), re); it != std::sregex_iterator(); ++it)
                find_.matches.push_back((size_t)it->position());
        } catch (...) {}
    } else {
        std::string hay = find_.caseSensitive ? textBuffer : std::string(textBuffer);
        std::string needle = find_.caseSensitive ? find_.query : std::string(find_.query);
        if (!find_.caseSensitive) {
            auto tl = [](std::string& s) { for (auto& c : s) c = static_cast<char>(tolower(static_cast<unsigned char>(c))); };
            tl(hay); tl(needle);
        }
        size_t pos = 0;
        while ((pos = hay.find(needle, pos)) != std::string::npos) {
            if (find_.wholeWord) {
                bool lw = (pos == 0 || !isalnum(textBuffer[pos-1]));
                bool rw = (pos + needle.size() >= textBuffer.size() || !isalnum(textBuffer[pos + needle.size()]));
                if (!lw || !rw) { pos += needle.size(); continue; }
            }
            find_.matches.push_back(pos); pos += needle.size();
        }
    }
}

void Application::doReplace() {
    if (find_.currentMatch < find_.matches.size()) {
        pushUndo();
        size_t m = find_.matches[find_.currentMatch];
        textBuffer.replace(m, find_.query.size(), find_.replace);
        invalidateLineIndex();
        selections_[0].anchor = selections_[0].cursor = m + find_.replace.size();
        dirty_ = true;
        findAllMatches();
    }
}
void Application::doReplaceAll() {
    if (find_.matches.empty()) return;
    pushUndo();
    for (int i = (int)find_.matches.size() - 1; i >= 0; --i)
        textBuffer.replace(find_.matches[i], find_.query.size(), find_.replace);
    invalidateLineIndex();
    dirty_ = true;
    findAllMatches();
}

void Application::detectSyntax() {
    if (openFilePath_.rfind("plugin://view/", 0) == 0 && activeTab_ < tabs_.size() && !tabs_[activeTab_].pluginSyntax.empty()) {
        syntax_->setPluginSyntax(tabs_[activeTab_].pluginSyntax, tabs_[activeTab_].pluginColorScheme);
        syntaxDirty_ = true; indentsDirty_ = true;
        return;
    }
    if (activeTab_ < tabs_.size() && !tabs_[activeTab_].manualSyntaxName.empty()) {
        syntax_->setLanguageByName(tabs_[activeTab_].manualSyntaxName);
        syntaxDirty_ = true; indentsDirty_ = true;
        return;
    }
    std::string syntaxKey = inferSyntaxKey(openFilePath_, openFile_, textBuffer);
    syntax_->setLanguage(syntaxKey);
    syntaxDirty_ = true; indentsDirty_ = true;
}

void Application::refreshGitStatus() {
    std::vector<std::string> roots = projectRoots();
    if (roots.empty() || gitStatusBusy_.exchange(true)) return;
    gitStatusAt_ = SDL_GetTicks() ? SDL_GetTicks() : 1;
    std::thread([this, roots] {
        GitStatus::Map fresh;
        for (auto& root : roots) GitStatus::collect(root, fresh);
        { std::lock_guard<std::mutex> lock(gitStatusMutex_); gitStatus_ = std::move(fresh); }
        gitStatusBusy_ = false;
    }).detach();
}

char Application::gitStateFor(const std::string& path) const {
    std::lock_guard<std::mutex> lock(gitStatusMutex_);
    if (gitStatus_.empty()) return 0;
    auto it = gitStatus_.find(GitStatus::normalize(path));
    return it == gitStatus_.end() ? 0 : it->second;
}

void Application::updateGitBranch() {
    refreshGitStatus();
    std::string dir;
    if (!sidebarRoot_.empty()) dir = sidebarRoot_;
    else if (!openFilePath_.empty()) dir = fs::path(openFilePath_).parent_path().string();
    if (dir.empty()) { std::lock_guard<std::mutex> lock(gitBranchMutex_); gitBranch_.clear(); return; }
    if (gitBranchBusy_.exchange(true)) return;
    std::thread([this, dir] {
        std::string branch;
#ifdef _WIN32
        HANDLE hRead, hWrite; SECURITY_ATTRIBUTES sa = {sizeof(sa), nullptr, TRUE};
        CreatePipe(&hRead, &hWrite, &sa, 0); SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);
        std::string cmd = "git -C \"" + dir + "\" rev-parse --abbrev-ref HEAD";
        STARTUPINFOA si = {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW; si.hStdOutput = hWrite; si.hStdError = nullptr; si.wShowWindow = SW_HIDE;
        PROCESS_INFORMATION pi = {};
        char cmdBuf[512]; strncpy(cmdBuf, cmd.c_str(), sizeof(cmdBuf)-1); cmdBuf[sizeof(cmdBuf)-1] = 0;
        if (CreateProcessA(nullptr, cmdBuf, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
            CloseHandle(hWrite);
            char buf[256]; DWORD rd;
            while (ReadFile(hRead, buf, sizeof(buf)-1, &rd, nullptr) && rd) { buf[rd] = 0; branch += buf; }
            CloseHandle(hRead); CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        } else { CloseHandle(hRead); CloseHandle(hWrite); }
#else
        std::string command = "git -C \"" + dir + "\" rev-parse --abbrev-ref HEAD 2>/dev/null";
        FILE* pipe = popen(command.c_str(), "r");
        if (!pipe) { gitBranchBusy_ = false; return; }
        char buf[256] = {}; while (fgets(buf, sizeof(buf), pipe)) branch += buf;
        pclose(pipe);
#endif
        while (!branch.empty() && (branch.back() == '\n' || branch.back() == '\r' || branch.back() == ' ' || branch.back() == '\t')) branch.pop_back();
        { std::lock_guard<std::mutex> lock(gitBranchMutex_); gitBranch_ = (branch.empty() || branch == "HEAD") ? "" : branch; }
        gitBranchBusy_ = false;
    }).detach();
}

// ── file ops ──

void Application::openFile(const std::string& path, bool preview) {
    std::string absPath;
    try { absPath = fs::absolute(path).string(); } catch (...) { absPath = path; }
    for (size_t i = 0; i < tabs_.size(); ++i) {
        std::error_code ec;
        if (!tabs_[i].filePath.empty() && fs::equivalent(tabs_[i].filePath, absPath, ec)) {
            if (tabs_[i].preview) { tabs_[i].preview = false; rememberRecentFile(absPath); saveSession(); }
            if (i != activeTab_) switchToTab(i);
            return;
        }
    }
    size_t previewIndex = tabs_.size();
    if (preview) for (size_t i = 0; i < tabs_.size(); ++i) if (tabs_[i].preview) { previewIndex = i; break; }
    saveCurrentTab();
    std::ifstream f(absPath, std::ios::binary); if (!f) return;
    uintmax_t fileSize = 0;
    try { fileSize = fs::file_size(absPath); } catch (...) {}
    constexpr uintmax_t guardedLoadLimit = 16ull * 1024ull * 1024ull;
    std::string text;
    size_t guardedTotalLines = 0;
    uint64_t windowStartByte = 0;
    uint64_t windowEndByte = 0;
    std::shared_ptr<FileBackedBuffer> largeBuffer;
    if (fileSize > guardedLoadLimit) {
        largeBuffer = std::make_shared<FileBackedBuffer>();
        if (!largeBuffer->open(absPath)) return;
        guardedTotalLines = largeBuffer->lineCount();
        text = readLargeFileWindow(*largeBuffer, 0, 64ull * 1024ull * 1024ull, windowStartByte, windowEndByte);
    } else {
        std::ostringstream ss; ss << f.rdbuf(); text = ss.str();
        fileEncodings_.erase(absPath);
        std::string decoded, encodingName;
        if (decodeOnOpen(text, decoded, encodingName)) { text = std::move(decoded); fileEncodings_[absPath] = encodingName; }
    }
    bool binaryView = isBinaryData(text);
    uintmax_t binaryFileSize = 0, binaryLoadedBytes = 0;
    if (binaryView) {
        binaryFileSize = fileSize;
        binaryLoadedBytes = std::min<uintmax_t>(text.size(), 256ull * 1024ull);
        text = binaryHexText(std::string_view(text).substr(0, static_cast<size_t>(binaryLoadedBytes)));
        largeBuffer.reset();
        guardedTotalLines = 0;
        windowStartByte = 0;
        windowEndByte = 0;
        fileSize = 0;
    }
    macLineEndingFiles_.erase(absPath);
    if (!binaryView && text.find('\r') != std::string::npos && text.find('\n') == std::string::npos) {  // Mac OS 9 files use CR alone
        std::replace(text.begin(), text.end(), '\r', '\n');
        macLineEndingFiles_.insert(absPath);
    }
    TabBuffer tab; tab.text = std::move(text); tab.filePath = absPath; tab.fileName = fs::path(absPath).filename().string(); tab.binaryView = binaryView;
    tab.binaryFileSize = binaryFileSize; tab.binaryLoadedBytes = binaryLoadedBytes;
    tab.largeFileGuarded = fileSize > guardedLoadLimit;
    tab.largeFileSize = fileSize;
    tab.largeFileTotalLines = guardedTotalLines;
    tab.largeFileWindowStartByte = windowStartByte;
    tab.largeFileWindowEndByte = windowEndByte;
    tab.largeFileBuffer = std::move(largeBuffer);
    tab.selections.emplace_back(0);
    tab.preview = preview;
    if (previewIndex < tabs_.size()) { tabs_[previewIndex] = std::move(tab); activeTab_ = previewIndex; }
    else { tabs_.push_back(std::move(tab)); activeTab_ = tabs_.size()-1; }
    textBuffer = tabs_[activeTab_].text; openFilePath_ = absPath; openFile_ = tabs_[activeTab_].fileName;
    invalidateLineIndex();
    largeFileGuarded_ = tabs_[activeTab_].largeFileGuarded; largeFileSize_ = tabs_[activeTab_].largeFileSize; largeFileTotalLines_ = tabs_[activeTab_].largeFileTotalLines; largeFileWindowFirstLine_ = tabs_[activeTab_].largeFileWindowFirstLine; largeFileWindowStartByte_ = tabs_[activeTab_].largeFileWindowStartByte; largeFileWindowEndByte_ = tabs_[activeTab_].largeFileWindowEndByte; largeFileBuffer_ = tabs_[activeTab_].largeFileBuffer;
    dirty_ = false; binaryView_ = binaryView; selections_.clear(); selections_.emplace_back(0);
    scrollY_ = 0; scrollX_ = 0; maxLineWidthDirty_ = true; undoStack_.clear(); redoStack_.clear(); foldedRegions_.clear(); markSaved(); if (!preview) restoreUndoFor(absPath); detectSyntax(); updateGitBranch();
    if (!preview) { rememberRecentFile(absPath); saveSession(); }
}
void Application::saveFile() {
    if (binaryView_) return;
    if (sendPluginViewWindowCommand("save")) {
        dirty_ = false;
        markSaved();
        if (activeTab_ < tabs_.size()) {
            tabs_[activeTab_].text = textBuffer;
            tabs_[activeTab_].dirty = false;
        }
        saveSession();
        return;
    }
    if (largeFileGuarded_) {
        if (!largeFileBuffer_ || openFilePath_.empty()) return;
        largeFileBuffer_->replaceOriginalRange(largeFileWindowStartByte_, largeFileWindowEndByte_, textBuffer);
        fs::path target(openFilePath_);
        fs::path tmp = target;
        tmp += ".morenotext-save";
        if (!largeFileBuffer_->saveTo(tmp)) {
            std::error_code cleanupEc;
            fs::remove(tmp, cleanupEc);
            return;
        }
        std::error_code ec;
        fs::rename(tmp, target, ec);
        if (ec) {
            fs::copy_file(tmp, target, fs::copy_options::overwrite_existing, ec);
            std::error_code cleanupEc;
            fs::remove(tmp, cleanupEc);
            if (ec) return;
        }
        largeFileBuffer_ = std::make_shared<FileBackedBuffer>();
        if (largeFileBuffer_->open(target)) {
            largeFileSize_ = largeFileBuffer_->fileSize();
            largeFileTotalLines_ = largeFileBuffer_->lineCount();
            largeFileWindowEndByte_ = largeFileWindowStartByte_ + static_cast<uint64_t>(textBuffer.size());
        }
        dirty_ = false;
        markSaved();
        if (activeTab_ < tabs_.size()) {
            tabs_[activeTab_].text = textBuffer;
            tabs_[activeTab_].dirty = false;
            tabs_[activeTab_].largeFileBuffer = largeFileBuffer_;
            tabs_[activeTab_].largeFileSize = largeFileSize_;
            tabs_[activeTab_].largeFileTotalLines = largeFileTotalLines_;
            tabs_[activeTab_].largeFileWindowStartByte = largeFileWindowStartByte_;
            tabs_[activeTab_].largeFileWindowEndByte = largeFileWindowEndByte_;
        }
        rememberRecentFile(openFilePath_);
        saveSession();
        updateGitBranch();
        return;
    }
    if (openFilePath_.empty()) { saveFileAs(); return; }
    firePluginEvent("on_pre_save");
    applySaveTransforms();
    std::ofstream f(openFilePath_, std::ios::binary);
    if (!f) return;
    f << encodeForSave(openFilePath_, textBuffer);
    f.close();
    noteFileTime(openFilePath_);
    firePluginEvent("on_post_save", true);
    if (openFilePath_ == SettingsManager::instance().path()) applyLiveSettings();
    dirty_ = false;
    markSaved();
    rememberRecentFile(openFilePath_);
    saveSession();
    updateGitBranch();
}
void Application::saveFileAs() {
#ifdef _WIN32
    closeAllPopups();
    inOsDialog_ = true;
    char buf[MAX_PATH] = {}; OPENFILENAMEA ofn = {}; ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = "All Files\0*.*\0Text Files\0*.txt\0"; ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT; ofn.lpstrDefExt = "txt";
    if (GetSaveFileNameA(&ofn)) { try { openFilePath_ = fs::absolute(buf).string(); } catch (...) { openFilePath_ = buf; } openFile_ = fs::path(openFilePath_).filename().string(); detectSyntax(); applyNewFileDefaults(openFilePath_); saveFile(); updateGitBranch(); }
    inOsDialog_ = false;
#endif
}
void Application::saveAll() {
    saveCurrentTab();
    for (auto& tab : tabs_) {
        if (tab.filePath.empty() || !tab.dirty) continue;
        std::ofstream f(tab.filePath, std::ios::binary);
        if (f && !tab.largeFileGuarded && !tab.binaryView) { f << encodeForSave(tab.filePath, tab.text); f.close(); noteFileTime(tab.filePath); tab.dirty = false; tab.savedHash = std::hash<std::string>{}(tab.text); rememberRecentFile(tab.filePath); }
    }
    loadTab(activeTab_);
}
void Application::revertFile() {
    if (openFilePath_.empty()) return;
    std::ifstream f(openFilePath_, std::ios::binary);
    if (!f) return;
    std::string before = textBuffer;
    size_t beforeCursor = selections_.empty() ? 0 : selections_[0].cursor;
    uintmax_t fileSize = 0;
    try { fileSize = fs::file_size(openFilePath_); } catch (...) {}
    constexpr uintmax_t guardedLoadLimit = 16ull * 1024ull * 1024ull;
    if (fileSize > guardedLoadLimit) {
        largeFileBuffer_ = std::make_shared<FileBackedBuffer>();
        if (!largeFileBuffer_->open(openFilePath_)) return;
        largeFileSize_ = largeFileBuffer_->fileSize();
        largeFileTotalLines_ = largeFileBuffer_->lineCount();
        largeFileWindowFirstLine_ = 0;
        textBuffer = readLargeFileWindow(*largeFileBuffer_, 0, 64ull * 1024ull * 1024ull, largeFileWindowStartByte_, largeFileWindowEndByte_);
        largeFileGuarded_ = true;
    } else {
        std::ostringstream ss; ss << f.rdbuf();
        textBuffer = ss.str();
        fileEncodings_.erase(openFilePath_);
        { std::string decoded, encodingName; if (decodeOnOpen(textBuffer, decoded, encodingName)) { textBuffer = std::move(decoded); fileEncodings_[openFilePath_] = encodingName; } }
        largeFileGuarded_ = false; largeFileSize_ = 0; largeFileTotalLines_ = 0; largeFileWindowFirstLine_ = 0; largeFileWindowStartByte_ = 0; largeFileWindowEndByte_ = 0; largeFileBuffer_.reset();
    }
    binaryView_ = isBinaryData(textBuffer);
    if (binaryView_) { binaryFileSize_ = textBuffer.size(); binaryLoadedBytes_ = std::min<uintmax_t>(textBuffer.size(), 256ull * 1024ull); textBuffer = binaryHexText(std::string_view(textBuffer).substr(0, static_cast<size_t>(binaryLoadedBytes_))); largeFileGuarded_ = false; largeFileSize_ = 0; largeFileTotalLines_ = 0; largeFileWindowFirstLine_ = 0; largeFileWindowStartByte_ = 0; largeFileWindowEndByte_ = 0; largeFileBuffer_.reset(); }
    else { binaryFileSize_ = 0; binaryLoadedBytes_ = 0; }
    invalidateLineIndex(); dirty_ = false; maxLineWidthDirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; selections_.clear(); selections_.emplace_back(std::min(beforeCursor, textBuffer.size()));
    // Reloading is itself an edit: keep the history so it can be undone.
    if (!binaryView_ && !largeFileGuarded_ && before != textBuffer) {
        undoStack_.push_back({std::make_shared<const std::string>(std::move(before)), beforeCursor, std::chrono::steady_clock::now() - std::chrono::hours(1)});
        redoStack_.clear();
    }
    markSaved();
}
void Application::openFileDialog() {
#ifdef _WIN32
    closeAllPopups();
    inOsDialog_ = true;
    char buf[MAX_PATH] = {}; OPENFILENAMEA ofn = {}; ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = "All Files\0*.*\0"; ofn.lpstrFile = buf; ofn.nMaxFile = MAX_PATH; ofn.Flags = OFN_FILEMUSTEXIST;
    if (GetOpenFileNameA(&ofn)) openFile(buf);
    inOsDialog_ = false;
#endif
}
void Application::newBuffer() {
    saveCurrentTab();
    TabBuffer tab; tab.fileName = "untitled"; tab.selections.emplace_back(0);
    tabs_.push_back(std::move(tab)); activeTab_ = tabs_.size()-1;
    textBuffer.clear(); invalidateLineIndex(); openFilePath_.clear(); openFile_ = "untitled"; dirty_ = false; binaryView_ = false;
    selections_.clear(); selections_.emplace_back(0); scrollY_ = 0; scrollX_ = 0; largeFileGuarded_ = false; largeFileSize_ = 0; largeFileTotalLines_ = 0; largeFileWindowFirstLine_ = 0; largeFileWindowStartByte_ = 0; largeFileWindowEndByte_ = 0; largeFileBuffer_.reset(); maxLineWidthDirty_ = true; undoStack_.clear(); redoStack_.clear(); foldedRegions_.clear(); markSaved(); detectSyntax(); saveSession();
}

void Application::toggleFullscreen() {
    fullscreen_ = !fullscreen_;
    SDL_SetWindowFullscreen(window_, fullscreen_ ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

void Application::toggleMaximize() {
#ifdef _WIN32
    HWND hwnd = reinterpret_cast<HWND>(nativeWindowHandle_);
    if (hwnd) {
        if (borderlessMaximized_) {
            SetWindowPos(hwnd, nullptr, restoreWindowX_, restoreWindowY_, restoreWindowW_, restoreWindowH_, SWP_NOZORDER | SWP_NOACTIVATE);
            DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_ROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
            borderlessMaximized_ = false;
        } else {
            RECT rect{}; GetWindowRect(hwnd, &rect);
            restoreWindowX_ = rect.left; restoreWindowY_ = rect.top; restoreWindowW_ = rect.right - rect.left; restoreWindowH_ = rect.bottom - rect.top;
            MONITORINFO monitor{sizeof(monitor)};
            GetMonitorInfoA(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
            RECT work = monitor.rcWork;
            SetWindowPos(hwnd, nullptr, work.left, work.top, work.right - work.left, work.bottom - work.top, SWP_NOZORDER | SWP_NOACTIVATE);
            DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
            DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
            borderlessMaximized_ = true;
        }
        return;
    }
#endif
    (SDL_GetWindowFlags(window_) & SDL_WINDOW_MAXIMIZED) ? SDL_RestoreWindow(window_) : SDL_MaximizeWindow(window_);
}

void Application::toggleBoldText() {
    std::string fontPath = findMonospaceFont();
    if (fontPath.empty()) return;
    fontBold_ = !fontBold_;
    fontAtlas().destroy();
    if (!fontAtlas().init(fontPath, fontSize_, getWindowBackingScale(window_), fontBold_)) return;
    maxLineWidthDirty_ = true;
    visualLines_.clear();
    auto& settings = SettingsManager::instance();
    settings.set("font_bold", fontBold_);
    settings.save();
}

void Application::openFolderDialog() {
    closeAllPopups();
    std::string path;
    inOsDialog_ = true;
    if (Platform::pickFolder(path)) loadFolder(path);
    inOsDialog_ = false;
}

void Application::loadFolder(const std::string& path) {
    sidebarRoot_ = path;
    sidebarTree_ = {};
    extraFolders_.clear();
    sidebarTree_.name = fs::path(path).filename().string();
    if (sidebarTree_.name.empty()) sidebarTree_.name = path;
    sidebarTree_.path = path;
    sidebarTree_.folder = true;
    sidebarTree_.expanded = true;
    buildSidebarNode(sidebarTree_);
    sidebarVisible_ = true;
    updateGitBranch();
#ifdef _WIN32
    sidebarWatchRunning_ = false;
    sidebarWatchRunning_ = true;
    std::thread([this, path] {
        int wideLen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        if (wideLen <= 1) return;
        std::wstring widePath((size_t)wideLen - 1, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, widePath.data(), wideLen);
        HANDLE dir = CreateFileW(widePath.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (dir == INVALID_HANDLE_VALUE) return;
        char buffer[4096];
        DWORD bytes = 0;
        while (sidebarWatchRunning_) {
            if (ReadDirectoryChangesW(dir, buffer, sizeof(buffer), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE, &bytes, nullptr, nullptr))
                sidebarRefreshPending_ = true;
        }
        CloseHandle(dir);
    }).detach();
#endif
}

void Application::buildSidebarNode(SidebarNode& node) {
    node.children.clear();
    std::vector<SidebarNode> folders, files;
    ExcludeRules rules = excludeRulesFor(node.path);
    try {
        for (auto& entry : fs::directory_iterator(node.path)) {
            SidebarNode child;
            child.path = entry.path().string();
            child.name = entry.path().filename().string();
            child.folder = entry.is_directory();
            if (child.folder ? rules.excludesFolder(child.name, entry.path().generic_string()) : rules.excludesFile(child.name, entry.path().generic_string())) continue;
            child.depth = node.depth + 1;
            child.extension = entry.path().extension().string();
            (child.folder ? folders : files).push_back(std::move(child));
        }
    } catch (...) { return; }
    auto byName = [](const SidebarNode& a, const SidebarNode& b) { return compareCaseInsensitive(a.name.c_str(), b.name.c_str()) < 0; };
    std::sort(folders.begin(), folders.end(), byName);
    std::sort(files.begin(), files.end(), byName);
    node.children.reserve(folders.size() + files.size());
    for (auto& child : folders) node.children.push_back(std::move(child));
    for (auto& child : files) node.children.push_back(std::move(child));
}

static void addSolidRect(std::vector<float>& v, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
    v.insert(v.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
}

void Application::drawSidebar(FontAtlas& font, float windowH, float titlebarH, float statusbarH) {
    UiTheme::ChromeScope chromeScope;
    if (!sidebarVisible_) return;
    std::vector<float> v;
    addSolidRect(v, 0, titlebarH, sidebarWidth_, windowH - statusbarH, UiTheme::instance().sideBar.r, UiTheme::instance().sideBar.g, UiTheme::instance().sideBar.b, 1.f);
    addSolidRect(v, sidebarWidth_ - 1.f, titlebarH, sidebarWidth_, windowH - statusbarH, UiTheme::instance().sideBarEdge.r, UiTheme::instance().sideBarEdge.g, UiTheme::instance().sideBarEdge.b, 1.f);
    float sidebarScale = std::clamp((float)sidebarFontSize_ / 14.f, 0.5f, 1.5f);
    struct SidebarTextDraw { std::string text; float x, y, scale, r, g, b; };
    std::vector<SidebarTextDraw> textDraws;
    auto addDisclosure = [&](float x, float rowY, bool expanded) {
        float r = 0.50f, g = 0.54f, b = 0.58f;
        if (expanded) v.insert(v.end(), {x + 1.f,rowY + 7.f,0,0,r,g,b,1, x + 9.f,rowY + 7.f,0,0,r,g,b,1, x + 5.f,rowY + 12.f,0,0,r,g,b,1});
        else v.insert(v.end(), {x + 3.f,rowY + 5.f,0,0,r,g,b,1, x + 3.f,rowY + 13.f,0,0,r,g,b,1, x + 8.f,rowY + 9.f,0,0,r,g,b,1});
    };
    auto addFolderIcon = [&](float x, float rowY) {
        addSolidRect(v, x + 1.f, rowY + 3.f, x + 7.f, rowY + 7.f, 0.47f, 0.50f, 0.53f, 1.f);
        addSolidRect(v, x, rowY + 6.f, x + 13.f, rowY + 16.f, 0.50f, 0.53f, 0.56f, 1.f);
    };
    auto addFileIcon = [&](float x, float rowY, float r, float g, float b, int kind) {
        if (kind == 0) {
            addSolidRect(v, x + 1.f, rowY + 5.f, x + 10.f, rowY + 6.f, r, g, b, 1.f);
            addSolidRect(v, x + 1.f, rowY + 8.f, x + 8.f, rowY + 9.f, r, g, b, 1.f);
            addSolidRect(v, x + 1.f, rowY + 11.f, x + 6.f, rowY + 12.f, r, g, b, 1.f);
            return;
        }
        addSolidRect(v, x, rowY + 2.f, x + 10.f, rowY + 16.f, 0.64f, 0.67f, 0.71f, 1.f);
        addSolidRect(v, x + 1.f, rowY + 3.f, x + 9.f, rowY + 15.f, UIC(0.105f, 0.115f, 0.135f), 1.f);
        if (kind == 1) {
            addSolidRect(v, x + 2.f, rowY + 6.f, x + 6.f, rowY + 7.f, r, g, b, 1.f);
            addSolidRect(v, x + 2.f, rowY + 9.f, x + 6.f, rowY + 10.f, r, g, b, 1.f);
            addSolidRect(v, x + 2.f, rowY + 11.f, x + 5.f, rowY + 12.f, r, g, b, 1.f);
        } else if (kind == 2) {
            v.insert(v.end(), {x + 1.f,rowY + 8.f,0,0,r,g,b,1, x + 4.f,rowY + 5.f,0,0,r,g,b,1, x + 4.f,rowY + 11.f,0,0,r,g,b,1});
            v.insert(v.end(), {x + 7.f,rowY + 8.f,0,0,r,g,b,1, x + 5.f,rowY + 5.f,0,0,r,g,b,1, x + 5.f,rowY + 11.f,0,0,r,g,b,1});
        } else if (kind == 3) {
            addSolidRect(v, x + 2.f, rowY + 6.f, x + 6.f, rowY + 7.f, r, g, b, 1.f);
            addSolidRect(v, x + 2.f, rowY + 9.f, x + 6.f, rowY + 10.f, r, g, b, 1.f);
        } else if (kind == 4) {
            addSolidRect(v, x + 2.f, rowY + 6.f, x + 3.f, rowY + 11.f, r, g, b, 1.f);
            addSolidRect(v, x + 4.f, rowY + 6.f, x + 5.f, rowY + 11.f, r, g, b, 1.f);
            addSolidRect(v, x + 6.f, rowY + 6.f, x + 7.f, rowY + 11.f, r, g, b, 1.f);
            addSolidRect(v, x + 2.f, rowY + 8.f, x + 7.f, rowY + 9.f, r, g, b, 1.f);
        } else if (kind == 5) {
            addSolidRect(v, x + 2.f, rowY + 10.f, x + 3.f, rowY + 12.f, r, g, b, 1.f);
            addSolidRect(v, x + 3.f, rowY + 8.f, x + 4.f, rowY + 10.f, r, g, b, 1.f);
            addSolidRect(v, x + 4.f, rowY + 6.f, x + 5.f, rowY + 8.f, r, g, b, 1.f);
            addSolidRect(v, x + 5.f, rowY + 5.f, x + 6.f, rowY + 7.f, r, g, b, 1.f);
        }
    };
    float rowH = 22.f, y = titlebarH + 26.f - sidebarScrollY_;
    sidebarContentH_ = 0.f;
    sidebarContentW_ = 0.f;
    auto roots = sidebarRoots();
    auto isRoot = [&](const SidebarNode& n) { return std::find(roots.begin(), roots.end(), &n) != roots.end(); };
    for (auto* rt : roots) if (!rt->name.empty()) sidebarContentH_ += rowH;
    std::function<void(SidebarNode&)> countNode = [&](SidebarNode& node) {
        if (!isRoot(node)) {
            sidebarContentH_ += rowH;
            float labelX = 8.f + node.depth * 14.f + 46.f;
            sidebarContentW_ = std::max(sidebarContentW_, labelX + font.measureText(node.name) * sidebarScale + 8.f);
        }
        if (node.folder && node.expanded) for (auto& child : node.children) countNode(child);
    };
    for (auto* rt : roots) {
        countNode(*rt);
        if (!rt->name.empty()) sidebarContentW_ = std::max(sidebarContentW_, 44.f + font.measureText(rt->name) * sidebarScale + 8.f);
    }
    bool showHScroll = sidebarContentW_ > sidebarWidth_ - 8.f;
    float hScrollH = showHScroll ? 14.f : 0.f;
    float maxScrollX = std::max(0.f, sidebarContentW_ - (sidebarWidth_ - 8.f));
    if (sidebarScrollX_ > maxScrollX) sidebarScrollX_ = maxScrollX;
    float viewH = windowH - statusbarH - titlebarH - 26.f - hScrollH;
    float maxScroll = std::max(0.f, sidebarContentH_ - viewH);
    if (sidebarScrollY_ > maxScroll) sidebarScrollY_ = maxScroll;
    // Flat like Sublime's side bar: a dim FOLDERS label, no header band, no bar under the root folder
    textDraws.push_back({"FOLDERS", 12.f, titlebarH + 4.f, sidebarScale * 0.82f, 0.46f, 0.48f, 0.52f});
    auto rowAt = [&](float rowY) { return !sidebarResizing_ && mouseX_ >= 0 && mouseX_ < sidebarWidth_ - 1.f && mouseY_ >= rowY - 3.f && mouseY_ < rowY + rowH - 3.f; };
    auto drawRootHeader = [&](SidebarNode& rt) {
        if (!rt.name.empty() && y + rowH >= titlebarH + 20.f && y <= windowH - statusbarH) {
            if (rowAt(y)) addSolidRect(v, 0.f, y - 3.f, sidebarWidth_ - 1.f, y + rowH - 3.f, UIC(0.13f, 0.145f, 0.17f), 1.f);
            addDisclosure(8.f - sidebarScrollX_, y, rt.expanded);
            addFolderIcon(20.f - sidebarScrollX_, y);
            textDraws.push_back({rt.name, 38.f - sidebarScrollX_, y + 4.f, sidebarScale, 0.93f, 0.93f, 0.95f});
        }
        y += rowH;
    };
    std::function<void(SidebarNode&)> drawNode = [&](SidebarNode& node) {
        if (!isRoot(node)) {
            float rowY = y; y += rowH;
            bool visible = rowY + rowH >= titlebarH + 20.f && rowY <= windowH - statusbarH;
            if (visible) {
                float x = 8.f + node.depth * 14.f - sidebarScrollX_;
                bool active = !node.folder && !openFilePath_.empty() && fs::absolute(node.path).string() == fs::absolute(openFilePath_).string();
                if (active) addSolidRect(v, 0.f, rowY - 3.f, sidebarWidth_ - 1.f, rowY + rowH - 3.f, UIC(0.18f, 0.20f, 0.25f), 1.f);
                else if (rowAt(rowY)) addSolidRect(v, 0.f, rowY - 3.f, sidebarWidth_ - 1.f, rowY + rowH - 3.f, UIC(0.13f, 0.145f, 0.17f), 1.f);
                float ir = 0.48f, ig = 0.52f, ib = 0.56f;
                std::string ext = node.extension;
                int iconKind = 0;
                if (ext == ".c" || ext == ".cc" || ext == ".cp" || ext == ".cpp" || ext == ".cxx" || ext == ".c++" || ext == ".h" || ext == ".hh" || ext == ".hpp" || ext == ".hxx" || ext == ".inl" || ext == ".inc" || ext == ".ixx" || ext == ".cppm" || ext == ".m" || ext == ".mm" || ext == ".java" || ext == ".cs" || ext == ".fs" || ext == ".fsx" || ext == ".vb" || ext == ".go" || ext == ".rs" || ext == ".swift" || ext == ".d" || ext == ".di" || ext == ".zig" || ext == ".nim" || ext == ".pas" || ext == ".pp" || ext == ".adb" || ext == ".ads") { ir = 0.30f; ig = 0.72f; ib = 0.90f; iconKind = 2; }
                else if (ext == ".py" || ext == ".pyw" || ext == ".rb" || ext == ".php" || ext == ".pl" || ext == ".pm" || ext == ".r" || ext == ".lua" || ext == ".tcl" || ext == ".groovy" || ext == ".gradle" || ext == ".kts" || ext == ".kt" || ext == ".scala" || ext == ".clj" || ext == ".cljs" || ext == ".ex" || ext == ".exs" || ext == ".erl" || ext == ".hrl" || ext == ".hs" || ext == ".lhs" || ext == ".jl") { ir = 0.88f; ig = 0.73f; ib = 0.22f; iconKind = 2; }
                else if (ext == ".js" || ext == ".mjs" || ext == ".cjs" || ext == ".jsx" || ext == ".ts" || ext == ".tsx" || ext == ".vue" || ext == ".svelte") { ir = 0.90f; ig = 0.70f; ib = 0.20f; iconKind = 2; }
                else if (ext == ".ps1" || ext == ".psm1" || ext == ".psd1") { ir = 0.35f; ig = 0.62f; ib = 0.92f; iconKind = 2; }
                else if (ext == ".asm" || ext == ".s" || ext == ".S" || ext == ".masm" || ext == ".nasm" || ext == ".inc" || ext == ".v" || ext == ".sv" || ext == ".vhd" || ext == ".vhdl") { ir = 0.72f; ig = 0.52f; ib = 0.90f; iconKind = 2; }
                else if (ext == ".bat" || ext == ".cmd" || ext == ".sh") { ir = 0.48f; ig = 0.78f; ib = 0.68f; iconKind = 5; }
                else if (ext == ".json" || ext == ".xml" || ext == ".yaml" || ext == ".yml" || ext == ".ini" || ext == ".cfg" || ext == ".toml" || ext == ".properties" || ext == ".graal") { ir = 0.42f; ig = 0.78f; ib = 0.48f; iconKind = 4; }
                else if (ext == ".csv") { ir = 0.42f; ig = 0.76f; ib = 0.56f; iconKind = 4; }
                else if (ext == ".gs2bc") { ir = 0.72f; ig = 0.62f; ib = 0.90f; iconKind = 3; }
                else if (ext == ".md") { ir = 0.62f; ig = 0.74f; ib = 0.92f; iconKind = 1; }
                else if (ext == ".txt") { ir = node.name == "CMakeLists.txt" ? 0.92f : 0.62f; ig = node.name == "CMakeLists.txt" ? 0.64f : 0.66f; ib = node.name == "CMakeLists.txt" ? 0.28f : 0.72f; iconKind = 3; }
                else if (node.name == "gradlew" || node.name == "gradlew.bat" || node.name.rfind("headless-revamp", 0) == 0) { ir = 0.48f; ig = 0.78f; ib = 0.68f; iconKind = 5; }
                else if (node.name == "Jenkinsfile" || node.name == "Makefile" || node.name == "GNUmakefile" || node.name == "Dockerfile" || node.name == "Rakefile" || node.name == "Gemfile" || node.name == "Vagrantfile") { ir = 0.92f; ig = 0.82f; ib = 0.34f; iconKind = 2; }
                else if (node.name == ".gitignore") { ir = 0.88f; ig = 0.72f; ib = 0.28f; iconKind = 4; }
                else if (!node.name.empty() && node.name[0] == '.') { ir = 0.62f; ig = 0.66f; ib = 0.72f; iconKind = 4; }
                float labelX = x + 36.f;
                if (node.folder) {
                    addDisclosure(x, rowY, node.expanded);
                    addFolderIcon(x + 12.f, rowY);
                    labelX = x + 29.f;
                } else {
                    float glyphX = x + 12.f;   // drawn page icons, not text glyphs, so every row lines up
                    addFileIcon(glyphX, rowY, ir, ig, ib, (!node.name.empty() && node.name[0] == '.') ? 0 : iconKind);
                    labelX = glyphX + 17.f;
                }
                float b = active ? 0.94f : 0.73f;
                float nr = b, ng = b, nb = b + 0.03f;
                if (char state = gitStateFor(node.path)) {
                    float dr = 0.90f, dg = 0.68f, db = 0.30f;                                 // modified
                    if (state == '?' || state == 'A') { dr = 0.48f; dg = 0.78f; db = 0.45f; }  // new
                    else if (state == 'D' || state == 'U') { dr = 0.90f; dg = 0.36f; db = 0.36f; }  // deleted, conflict
                    else if (state == 'R') { dr = 0.45f; dg = 0.70f; db = 0.92f; }
                    if (!node.folder) { nr = dr; ng = dg; nb = db; }
                    float dotX = sidebarWidth_ - 22.f;
                    addSolidRect(v, dotX, rowY + 6.f, dotX + 6.f, rowY + 12.f, dr, dg, db, 1.f);
                }
                textDraws.push_back({node.name, labelX, node.folder ? rowY + 3.f : rowY, sidebarScale, nr, ng, nb});
            }
        }
        if (node.folder && node.expanded) for (auto& child : node.children) drawNode(child);
    };
    for (auto* rt : roots) { drawRootHeader(*rt); drawNode(*rt); }
    if (sidebarContentH_ > viewH) {
        float thumbH = std::max(20.f, viewH * (viewH / sidebarContentH_));
        float thumbY = titlebarH + (sidebarScrollY_ / maxScroll) * (viewH - thumbH);
        float trackLeft = sidebarWidth_ - 8.f;
        float thumbX = trackLeft + 2.f;
        (void)trackLeft;   // no track fill: just a slim thumb, so the divider stays easy to see and grab
        addSolidRect(v, thumbX + 1.f, thumbY, thumbX + 4.f, thumbY + thumbH, UIC(0.30f, 0.31f, 0.34f), 1.f);
    }
    glEnable(GL_SCISSOR_TEST); GLRenderer::scissor(0, (int)(statusbarH + hScrollH), (int)sidebarWidth_, (int)(windowH - titlebarH - statusbarH - hScrollH));
    if (!v.empty()) {
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, v.size()*sizeof(float), v.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(v.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
    }
    float sidebarTextRight = sidebarWidth_ - 14.f;
    GLRenderer::scissor(0, (int)(statusbarH + hScrollH), (int)sidebarTextRight, (int)(windowH - titlebarH - statusbarH - hScrollH));
    for (const auto& td : textDraws) font.drawTextScaledClipped(td.text, td.x, td.y, td.scale, 0.f, sidebarTextRight, td.r, td.g, td.b, 1.f);
    glDisable(GL_SCISSOR_TEST);
    if (showHScroll) {
        float trackY = windowH - statusbarH - hScrollH;
        float trackW = sidebarWidth_ - 8.f;
        float thumbW = std::max(24.f, trackW * (trackW / sidebarContentW_));
        float thumbX = maxScrollX > 0.f ? (sidebarScrollX_ / maxScrollX) * (trackW - thumbW) : 0.f;
        std::vector<float> scrollbar;
        addSolidRect(scrollbar, 0.f, trackY, trackW, trackY + hScrollH, UIC(0.105f, 0.105f, 0.125f), 1.f);
        addSolidRect(scrollbar, thumbX, trackY + 3.f, thumbX + thumbW, trackY + 9.f, UIC(0.37f, 0.37f, 0.37f), 1.f);
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, scrollbar.size()*sizeof(float), scrollbar.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(scrollbar.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
    }
}

bool Application::handleSidebarEvent(const SDL_Event& e, float windowH, float titlebarH, float statusbarH) {
    if (!sidebarVisible_) return false;
    if (e.type == SDL_MOUSEMOTION) {
        bool overDivider = (sidebarResizing_ || ((float)e.motion.x >= sidebarWidth_ - 3.f && (float)e.motion.x <= sidebarWidth_ + 5.f)) && e.motion.y >= titlebarH && e.motion.y <= windowH - statusbarH;
        SDL_SetCursor(overDivider && sidebarResizeCursor_ ? sidebarResizeCursor_ : SDL_GetDefaultCursor());
    }
    bool showHScroll = sidebarContentW_ > sidebarWidth_ - 8.f;
    float hScrollH = showHScroll ? 14.f : 0.f;
    float maxScrollX = std::max(0.f, sidebarContentW_ - (sidebarWidth_ - 8.f));
    float viewH = windowH - statusbarH - titlebarH - 26.f - hScrollH;
    float maxScroll = std::max(0.f, sidebarContentH_ - viewH);
    auto clampSidebarScroll = [&] {
        if (sidebarScrollY_ < 0.f) sidebarScrollY_ = 0.f;
        if (sidebarScrollY_ > maxScroll) sidebarScrollY_ = maxScroll;
    };
    auto sidebarThumb = [&] (float& thumbY, float& thumbH) {
        thumbH = sidebarContentH_ > 0.f ? std::max(20.f, viewH * (viewH / sidebarContentH_)) : viewH;
        if (thumbH > viewH) thumbH = viewH;
        thumbY = maxScroll > 0.f ? titlebarH + (sidebarScrollY_ / maxScroll) * (viewH - thumbH) : titlebarH;
    };
    auto clampSidebarScrollX = [&] {
        if (sidebarScrollX_ < 0.f) sidebarScrollX_ = 0.f;
        if (sidebarScrollX_ > maxScrollX) sidebarScrollX_ = maxScrollX;
    };
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 && sidebarHScrollbarDragging_) {
        sidebarHScrollbarDragging_ = false;
        return true;
    }
    if (e.type == SDL_MOUSEMOTION && sidebarHScrollbarDragging_) {
        float trackW = sidebarWidth_ - 8.f;
        float thumbW = std::max(24.f, trackW * (trackW / sidebarContentW_));
        float delta = (float)e.motion.x - sidebarHScrollbarDragStartX_;
        sidebarScrollX_ = sidebarHScrollbarDragStartScrollX_ + delta * (maxScrollX / std::max(1.f, trackW - thumbW));
        clampSidebarScrollX();
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 && sidebarScrollbarDragging_) {
        sidebarScrollbarDragging_ = false;
        return true;
    }
    if (e.type == SDL_MOUSEMOTION && sidebarScrollbarDragging_) {
        float delta = (float)e.motion.y - sidebarScrollbarDragStartY_;
        float scale = viewH > 0.f ? sidebarContentH_ / viewH : 1.f;
        sidebarScrollY_ = sidebarScrollbarDragStartScrollY_ + delta * scale;
        clampSidebarScroll();
        return true;
    }
    if (e.type == SDL_MOUSEWHEEL && mouseX_ >= 0 && mouseX_ <= sidebarWidth_ && mouseY_ >= titlebarH + 20.f && mouseY_ <= windowH - statusbarH) {
        if ((SDL_GetModState() & KMOD_CTRL) && e.wheel.y != 0) {
            sidebarFontSize_ = std::clamp(sidebarFontSize_ + e.wheel.y, 7, 44);
            auto& settings = SettingsManager::instance();
            settings.set("sidebar_font_size", sidebarFontSize_);
            settings.save();
            return true;
        }
        if ((SDL_GetModState() & KMOD_SHIFT) && maxScrollX > 0.f) {
            sidebarScrollX_ -= e.wheel.y * 44.f;
            clampSidebarScrollX();
            return true;
        }
        sidebarScrollY_ -= e.wheel.y * 44.f;
        clampSidebarScroll();
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && showHScroll && e.button.x >= 0 && e.button.x <= sidebarWidth_ && e.button.y >= windowH - statusbarH - hScrollH && e.button.y <= windowH - statusbarH) {
        sidebarHScrollbarDragging_ = true;
        sidebarHScrollbarDragStartX_ = (float)e.button.x;
        sidebarHScrollbarDragStartScrollX_ = sidebarScrollX_;
        return true;
    }
    // The divider wins over the scroll bar thumb that sits beside it, and the grab area is wider than the 1px line
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && e.button.x >= sidebarWidth_ - 3 && e.button.x <= sidebarWidth_ + 5 && e.button.y >= titlebarH && e.button.y <= windowH - statusbarH) {
        sidebarResizing_ = true;
        SDL_CaptureMouse(SDL_TRUE);   // keep getting motion and the release even when the pointer leaves the window
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 && sidebarResizing_) {
        sidebarResizing_ = false;
        SDL_CaptureMouse(SDL_FALSE);
        auto& settings = SettingsManager::instance();
        settings.set("sidebar_width", static_cast<int>(sidebarWidth_));
        settings.save();
        return true;
    }
    if (e.type == SDL_MOUSEMOTION && sidebarResizing_) {
        int winW = 0, winH = 0;
        SDL_GetWindowSize(window_, &winW, &winH);
        sidebarWidth_ = std::clamp((float)e.motion.x, 120.f, std::max(420.f, winW * 0.7f));
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && sidebarContentH_ > viewH && e.button.x >= sidebarWidth_ - 8 && e.button.x < sidebarWidth_ - 3 && e.button.y >= titlebarH && e.button.y <= windowH - statusbarH) {
        float thumbY = 0.f, thumbH = viewH;
        sidebarThumb(thumbY, thumbH);
        float my = (float)e.button.y;
        if (my >= thumbY && my <= thumbY + thumbH) {
            sidebarScrollbarDragging_ = true;
            sidebarScrollbarDragStartY_ = my;
            sidebarScrollbarDragStartScrollY_ = sidebarScrollY_;
            return true;
        }
    }
    if (e.type == SDL_MOUSEMOTION && sidebarContextOpen_) {
        float mx = (float)e.motion.x, my = (float)e.motion.y, itemH = 24.f, popW = 260.f;
        float popH = 4.f + sidebarContextItems_.size() * itemH;
        sidebarContextHover_ = (mx >= sidebarContextX_ && mx <= sidebarContextX_ + popW && my >= sidebarContextY_ && my <= sidebarContextY_ + popH) ? (int)((my - sidebarContextY_ - 2.f) / itemH) : -1;
        if (sidebarContextHover_ >= 0 && sidebarContextHover_ < (int)sidebarContextItems_.size() && sidebarContextItems_[sidebarContextHover_].separator) sidebarContextHover_ = -1;
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && sidebarContextOpen_) {
        float mx = (float)e.button.x, my = (float)e.button.y, itemH = 24.f, popW = 260.f;
        float popH = 4.f + sidebarContextItems_.size() * itemH;
        if (mx >= sidebarContextX_ && mx <= sidebarContextX_ + popW && my >= sidebarContextY_ && my <= sidebarContextY_ + popH) {
            int idx = (int)((my - sidebarContextY_ - 2.f) / itemH);
            if (idx >= 0 && idx < (int)sidebarContextItems_.size() && !sidebarContextItems_[idx].separator) {
                int action = sidebarContextItems_[idx].action;
                std::string path = sidebarContextNode_.path;
                if (action == 2) openFolderDialog();
                else if (action == 0 || action == 1 || action == 3 || action == 6 || action == 7 || action == 8 || action == 9 || action == 12) sidebarContextAction(action, sidebarContextNode_);
                else if (action == 4) SDL_SetClipboardText(path.c_str());
#ifdef _WIN32
                else if (action == 5 || action == 11) {
                    std::string dir = sidebarContextNode_.folder ? path : fs::path(path).parent_path().string();
                    ShellExecuteA(nullptr, "open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                } else if (action == 10) {
                    removeFolderFromProject(path);
                }
#endif
            }
            sidebarContextOpen_ = false;
            return true;
        }
        sidebarContextOpen_ = false;
        return true;
    }
    auto openSidebarContext = [&](SidebarNode& node, float mx, float my, bool root) {
        sidebarContextNode_ = node;
        sidebarContextItems_ = sidebarMenuItems(node.folder, root);
        sidebarContextX_ = mx;
        sidebarContextY_ = my;
        sidebarContextHover_ = -1;
        sidebarContextOpen_ = true;
    };
    auto hitSidebarNode = [&](float my, SidebarNode*& outNode, bool& root) {
    float rowH = 22.f, y = titlebarH + 26.f - sidebarScrollY_;
        outNode = nullptr; root = false;
        auto roots = sidebarRoots();
        auto isRoot = [&](const SidebarNode& n) { return std::find(roots.begin(), roots.end(), &n) != roots.end(); };
        std::function<bool(SidebarNode&)> hitNode = [&](SidebarNode& node) -> bool {
            if (!isRoot(node)) {
                float rowY = y; y += rowH;
                if (my >= rowY - 3.f && my < rowY + rowH - 3.f) { outNode = &node; return true; }
            }
            if (node.folder && node.expanded) for (auto& child : node.children) if (hitNode(child)) return true;
            return false;
        };
        for (auto* rt : roots) {
            if (!rt->name.empty()) {
                if (my >= y - 3.f && my < y + rowH - 3.f) { outNode = rt; root = true; return true; }
                y += rowH;
            }
            if (hitNode(*rt)) return true;
        }
        return false;
    };
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3 && e.button.x <= sidebarWidth_ && e.button.y >= titlebarH && e.button.y <= windowH - statusbarH) {
        SidebarNode* node = nullptr; bool root = false;
        if (hitSidebarNode((float)e.button.y, node, root) && node) openSidebarContext(*node, (float)e.button.x, (float)e.button.y, root);
        return true;
    }
    if (e.type != SDL_MOUSEBUTTONDOWN || e.button.button != 1 || e.button.x > sidebarWidth_ || e.button.y < titlebarH || e.button.y > windowH - statusbarH) return false;
    float rowH = 22.f, y = titlebarH + 26.f - sidebarScrollY_, mx = (float)e.button.x, my = (float)e.button.y;
    auto roots = sidebarRoots();
    auto isRoot = [&](const SidebarNode& n) { return std::find(roots.begin(), roots.end(), &n) != roots.end(); };
    std::function<bool(SidebarNode&)> hitNode = [&](SidebarNode& node) -> bool {
        if (!isRoot(node)) {
            float rowY = y; y += rowH;
            if (my >= rowY - 3.f && my < rowY + rowH - 3.f) {
                if (node.folder) {
                    node.expanded = !node.expanded;
                    if (node.expanded && node.children.empty()) buildSidebarNode(node);
                } else openFile(node.path, e.button.clicks < 2);
                return true;
            }
        }
        if (node.folder && node.expanded) for (auto& child : node.children) if (hitNode(child)) return true;
        return false;
    };
    for (auto* rt : roots) {
        if (!rt->name.empty()) {
            if (my >= y - 3.f && my < y + rowH - 3.f) { rt->expanded = !rt->expanded; return true; }
            y += rowH;
        }
        if (hitNode(*rt)) return true;
    }
    return false;
}

// ── undo/redo ──

void Application::pushUndo() {
    auto now = std::chrono::steady_clock::now();
    // Edits made in quick succession share one undo step: keep the snapshot taken before the first of them.
    if (!undoStack_.empty() && (now - undoStack_.back().time) < undoWindow_) { undoStack_.back().time = now; redoStack_.clear(); return; }
    undoStack_.push_back({std::make_shared<const std::string>(textBuffer), selections_[0].cursor, now});
    if (undoStack_.size() > 10000) undoStack_.erase(undoStack_.begin());
    redoStack_.clear();
}
void Application::markSaved() {
    savedHash_ = std::hash<std::string>{}(textBuffer);
    if (activeTab_ < tabs_.size()) tabs_[activeTab_].savedHash = savedHash_;
}
void Application::doUndo() { if (binaryView_ || undoStack_.empty()) return; redoStack_.push_back({std::make_shared<const std::string>(textBuffer), selections_[0].cursor, std::chrono::steady_clock::now()}); textBuffer = *undoStack_.back().text; invalidateLineIndex(); selections_.clear(); selections_.emplace_back(std::min(undoStack_.back().cursorPos, textBuffer.size())); undoStack_.pop_back(); dirty_ = std::hash<std::string>{}(textBuffer) != savedHash_; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; }
void Application::doRedo() { if (binaryView_ || redoStack_.empty()) return; undoStack_.push_back({std::make_shared<const std::string>(textBuffer), selections_[0].cursor, std::chrono::steady_clock::now()}); textBuffer = *redoStack_.back().text; invalidateLineIndex(); selections_.clear(); selections_.emplace_back(std::min(redoStack_.back().cursorPos, textBuffer.size())); redoStack_.pop_back(); dirty_ = std::hash<std::string>{}(textBuffer) != savedHash_; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; }

// ── folding ──

bool Application::isFolded(size_t line) const {
    int ln = static_cast<int>(line);
    for (const auto& region : foldedRegions_)
        if (ln > region.first && ln <= region.second) return true;
    return false;
}

bool Application::isFoldStart(size_t line) const {
    int ln = static_cast<int>(line);
    return std::any_of(foldedRegions_.begin(), foldedRegions_.end(), [ln](const auto& region) {
        return region.first == ln;
    });
}

bool Application::isFoldableLine(size_t line) const {
    if (line >= totalLines()) return false;
    size_t ls = lineStartForLine(line), le = lineEnd(ls);
    while (le > ls && (textBuffer[le - 1] == ' ' || textBuffer[le - 1] == '\t')) --le;
    if (le > ls && textBuffer[le - 1] == '{') return true;
    if (line + 1 < totalLines()) {
        int curInd = (line < lineIndents_.size()) ? lineIndents_[line] : 0;
        int nxtInd = (line + 1 < lineIndents_.size()) ? lineIndents_[line + 1] : 0;
        return nxtInd > curInd;
    }
    return false;
}

size_t Application::findFoldEnd(size_t startLine) const {
    size_t ls = lineStartForLine(startLine), le = lineEnd(ls);
    size_t trimmed = le;
    while (trimmed > ls && (textBuffer[trimmed - 1] == ' ' || textBuffer[trimmed - 1] == '\t')) --trimmed;
    if (trimmed > ls && textBuffer[trimmed - 1] == '{') {
        int depth = 1;
        for (size_t pos = trimmed; pos < textBuffer.size(); ++pos) {
            if (textBuffer[pos] == '{') ++depth;
            else if (textBuffer[pos] == '}') {
                if (--depth == 0) return lineOfPos(pos);
            }
        }
    }
    if (startLine + 1 < totalLines()) {
        int baseInd = (startLine < lineIndents_.size()) ? lineIndents_[startLine] : 0;
        size_t end = startLine;
        for (size_t ln = startLine + 1; ln < totalLines(); ++ln) {
            int ind = (ln < lineIndents_.size()) ? lineIndents_[ln] : 0;
            size_t rowStart = lineStartForLine(ln), rowEnd = lineEnd(rowStart);
            bool blank = rowStart == rowEnd;
            if (!blank && ind <= baseInd) break;
            end = ln;
        }
        return end;
    }
    return startLine;
}

void Application::toggleFold(size_t line) {
    int ln = static_cast<int>(line);
    auto it = std::find_if(foldedRegions_.begin(), foldedRegions_.end(), [ln](const auto& region) {
        return region.first == ln;
    });
    if (it != foldedRegions_.end()) { foldedRegions_.erase(it); return; }
    computeLineIndents();
    if (!isFoldableLine(line)) return;
    size_t end = findFoldEnd(line);
    if (end > line) foldedRegions_.insert({ln, static_cast<int>(end)});
}

void Application::foldAll() {
    computeLineIndents();
    foldedRegions_.clear();
    for (size_t ln = 0; ln < totalLines(); ++ln) {
        if (!isFoldableLine(ln)) continue;
        size_t end = findFoldEnd(ln);
        if (end > ln) foldedRegions_.insert({static_cast<int>(ln), static_cast<int>(end)});
    }
}

void Application::unfoldAll() {
    foldedRegions_.clear();
}

void Application::ensurePopupWindow() {
    if (popupWin_) return;
    popupWin_ = SDL_CreateWindow("popup", 0, 0, 1, 1,
        SDL_WINDOW_BORDERLESS | SDL_WINDOW_ALWAYS_ON_TOP | SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_ALLOW_HIGHDPI);
#ifdef _WIN32
    SDL_SysWMinfo wmInfo; SDL_VERSION(&wmInfo.version);
    if (popupWin_ && SDL_GetWindowWMInfo(popupWin_, &wmInfo)) {
        HWND hwnd = reinterpret_cast<HWND>(wmInfo.info.win.window);
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
        SetLayeredWindowAttributes(hwnd, RGB(30, 30, 30), 0, LWA_COLORKEY);
    }
#endif
}

void Application::hidePopupWindow() {
    if (popupWin_) SDL_HideWindow(popupWin_);
}

void Application::shapePopupWindowForMenu() {
#ifdef _WIN32
    if (!popupWin_) return;
    SDL_SysWMinfo wmInfo; SDL_VERSION(&wmInfo.version);
    if (!SDL_GetWindowWMInfo(popupWin_, &wmInfo)) return;
    SDL_Rect mainRect{}, submenuRect{}; bool hasSubmenu = false;
    titlebar_->getMenuPanelRects(uiFontAtlas(), 32000, 32000, mainRect, submenuRect, hasSubmenu);
    HRGN region = CreateRectRgn(mainRect.x + 3, mainRect.y + 3, mainRect.x + mainRect.w + 3, mainRect.y + mainRect.h + 3);
    if (hasSubmenu && submenuRect.w > 0 && submenuRect.h > 0) {
        HRGN submenu = CreateRectRgn(submenuRect.x + 3, submenuRect.y + 3, submenuRect.x + submenuRect.w + 3, submenuRect.y + submenuRect.h + 3);
        CombineRgn(region, region, submenu, RGN_OR);
        DeleteObject(submenu);
    }
    SDL_Rect flyoutRect{};
    if (titlebar_->getMenuFlyoutRect(uiFontAtlas(), flyoutRect)) {
        HRGN flyout = CreateRectRgn(flyoutRect.x + 3, flyoutRect.y + 3, flyoutRect.x + flyoutRect.w + 3, flyoutRect.y + flyoutRect.h + 3);
        CombineRgn(region, region, flyout, RGN_OR);
        DeleteObject(flyout);
    }
    SetWindowRgn(reinterpret_cast<HWND>(wmInfo.info.win.window), region, TRUE);
#endif
}

void Application::clearPopupWindowShape() {
#ifdef _WIN32
    if (!popupWin_) return;
    SDL_SysWMinfo wmInfo; SDL_VERSION(&wmInfo.version);
    if (SDL_GetWindowWMInfo(popupWin_, &wmInfo)) SetWindowRgn(reinterpret_cast<HWND>(wmInfo.info.win.window), nullptr, TRUE);
#endif
}

static void drawPopupClearRect(int w, int h) {
    std::vector<float> verts = {0,0,0,0,0.118f,0.118f,0.118f,1.f, 0,(float)h,0,0,0.118f,0.118f,0.118f,1.f, (float)w,(float)h,0,0,0.118f,0.118f,0.118f,1.f,
        0,0,0,0,0.118f,0.118f,0.118f,1.f, (float)w,(float)h,0,0,0.118f,0.118f,0.118f,1.f, (float)w,0,0,0,0.118f,0.118f,0.118f,1.f};
    GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
    glBufferData(GL_ARRAY_BUFFER, verts.size()*sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
    glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, 6); glBindVertexArray(0); GLRenderer::setDrawMode(0);
}

void Application::renderPopupToWindow(int x, int y, int w, int h) {
    ensurePopupWindow();
    popupScreenX_ = x; popupScreenY_ = y;
    SDL_SetWindowPosition(popupWin_, x, y);
    SDL_SetWindowSize(popupWin_, w, h);
    SDL_ShowWindow(popupWin_);
    if (SDL_GL_MakeCurrent(popupWin_, glContext_) != 0) return;
    int pw = 0, ph = 0, pdw = 0, pdh = 0;
    getWindowSizes(popupWin_, pw, ph, pdw, pdh);
    GLRenderer::resize(pw, ph, pdw, pdh);
    GLRenderer::beginFrame();
    drawPopupClearRect(pw, ph);
}

void Application::convertIndentation(bool toSpaces) {
    pushUndo();
    std::string result; result.reserve(textBuffer.size());
    size_t i = 0;
    while (i < textBuffer.size()) {
        if (i == 0 || textBuffer[i-1] == '\n') {
            int spaces = 0;
            while (i < textBuffer.size() && textBuffer[i] == ' ') { ++spaces; ++i; }
            int tabs = 0;
            while (i < textBuffer.size() && textBuffer[i] == '\t') { ++tabs; ++i; }
            if (toSpaces) {
                int totalSpaces = spaces + tabs * tabSize_;
                result.append(totalSpaces, ' ');
            } else {
                int totalCols = spaces + tabs * tabSize_;
                int fullTabs = totalCols / tabSize_;
                int rem = totalCols % tabSize_;
                result.append(fullTabs, '\t');
                result.append(rem, ' ');
            }
        } else {
            result += textBuffer[i]; ++i;
        }
    }
    textBuffer = std::move(result);
    dirty_ = true;
}

void Application::guessIndent() {
    size_t i = 0, spaceLines = 0, tabLines = 0, totalSpaceWidth = 0, spaceWidthCount = 0;
    while (i < textBuffer.size()) {
        if (i == 0 || textBuffer[i-1] == '\n') {
            if (i < textBuffer.size() && textBuffer[i] == '\t') { ++tabLines; ++i; }
            else {
                int sp = 0;
                while (i < textBuffer.size() && textBuffer[i] == ' ') { ++sp; ++i; }
                if (sp > 0) { ++spaceLines; totalSpaceWidth += sp; ++spaceWidthCount; }
            }
        } else ++i;
    }
    if (spaceLines == 0 && tabLines == 0) return;
    useTabs_ = (tabLines > spaceLines);
    if (spaceWidthCount > 0) {
        int avg = (int)(totalSpaceWidth / spaceWidthCount);
        // snap to nearest common indent size
        int best = 2;
        for (int c : {2,3,4,8}) { if (abs(c - avg) < abs(best - avg)) best = c; }
        tabSize_ = best;
    }
    syntax_->setTabSize(tabSize_);
    syntax_->setUseTabs(useTabs_);
}

void Application::computeLineIndents() {
    if (!indentsDirty_) return;
    indentsDirty_ = false;
    lineIndents_.resize(totalLines(), 0);
    size_t li = 0, pos = 0;
    while (pos <= textBuffer.size() && li < lineIndents_.size()) {
        int indent = 0;
        while (pos + indent < textBuffer.size() && textBuffer[pos + indent] == ' ') ++indent;
        int extra = indent;
        while (pos + extra < textBuffer.size() && textBuffer[pos + extra] == '\t') ++extra;
        size_t targetLine = largeFileGuarded_ ? largeFileWindowFirstLine_ + li : li;
        if (targetLine >= lineIndents_.size()) break;
        lineIndents_[targetLine] = (extra > indent) ? (indent + (extra - indent) * tabSize_) : indent;
        ++li;
        size_t nl = textBuffer.find('\n', pos);
        if (nl == std::string::npos) break;
        pos = nl + 1;
    }
}

void Application::computeMaxLineWidth() {
    if (!maxLineWidthDirty_) return;
    maxLineWidthDirty_ = false;
    maxLineWidth_ = 0.f;
    if (largeFileGuarded_) {
        maxLineWidth_ = fontAtlas().measureText(" ") * 240.f;
        return;
    }
    size_t pos = 0;
    while (pos <= textBuffer.size()) {
        size_t end = textBuffer.find('\n', pos);
        if (end == std::string::npos) end = textBuffer.size();
        size_t len = end - pos;
        float width = len > 8192 ? static_cast<float>(len) * fontAtlas().getGlyph(' ').advance : fontAtlas().measureText(std::string_view(textBuffer.data() + pos, len));
        maxLineWidth_ = std::max(maxLineWidth_, width);
        if (end >= textBuffer.size()) break;
        pos = end + 1;
    }
}

// ── tabs ──

void Application::saveCurrentTab() {
    if (activeTab_ >= tabs_.size()) return;
    auto& tab = tabs_[activeTab_];
    tab.text = textBuffer; tab.filePath = openFilePath_; tab.fileName = openFile_;
    tab.selections = selections_; tab.scrollY = scrollY_;
    tab.undoStack = undoStack_; tab.redoStack = redoStack_; tab.savedHash = savedHash_;  // snapshots are shared, so this copies pointers only
    tab.foldedRegions = foldedRegions_; tab.dirty = dirty_; tab.binaryView = binaryView_; tab.binaryFileSize = binaryFileSize_; tab.binaryLoadedBytes = binaryLoadedBytes_; tab.largeFileGuarded = largeFileGuarded_; tab.largeFileSize = largeFileSize_; tab.largeFileTotalLines = largeFileTotalLines_; tab.largeFileWindowFirstLine = largeFileWindowFirstLine_; tab.largeFileWindowStartByte = largeFileWindowStartByte_; tab.largeFileWindowEndByte = largeFileWindowEndByte_; tab.largeFileBuffer = largeFileBuffer_; tab.desiredCursorX = desiredCursorX_;
    if (activeGroup_ < editorGroups_.size()) editorGroups_[activeGroup_].tab = activeTab_;
}

void Application::loadTab(size_t index) {
    if (index >= tabs_.size()) return;
    auto& tab = tabs_[index];
    textBuffer = tab.text; invalidateLineIndex(); openFilePath_ = tab.filePath; openFile_ = tab.fileName;
    selections_ = tab.selections; scrollY_ = tab.scrollY;
    undoStack_ = tab.undoStack; redoStack_ = tab.redoStack; savedHash_ = tab.savedHash;
    foldedRegions_ = tab.foldedRegions; dirty_ = tab.dirty; binaryView_ = tab.binaryView; binaryFileSize_ = tab.binaryFileSize; binaryLoadedBytes_ = tab.binaryLoadedBytes; desiredCursorX_ = tab.desiredCursorX;
    largeFileGuarded_ = tab.largeFileGuarded; largeFileSize_ = tab.largeFileSize; largeFileTotalLines_ = tab.largeFileTotalLines; largeFileWindowFirstLine_ = tab.largeFileWindowFirstLine; largeFileWindowStartByte_ = tab.largeFileWindowStartByte; largeFileWindowEndByte_ = tab.largeFileWindowEndByte; largeFileBuffer_ = tab.largeFileBuffer;
    activeTab_ = index; scrollX_ = 0; maxLineWidthDirty_ = true; detectSyntax(); updateGitBranch();
    if (activeGroup_ < editorGroups_.size()) editorGroups_[activeGroup_].tab = activeTab_;
}

void Application::normalizeEditorGroups() {
    if (tabs_.empty()) {
        editorGroups_.clear();
        activeGroup_ = 0;
        return;
    }
    if (editorGroups_.empty()) editorGroups_.push_back({std::min(activeTab_, tabs_.size() - 1)});
    for (auto& group : editorGroups_) {
        if (group.tab >= tabs_.size()) group.tab = tabs_.size() - 1;
    }
    editorGroups_.erase(std::remove_if(editorGroups_.begin(), editorGroups_.end(), [&](const EditorGroup& group) {
        return group.tab >= tabs_.size();
    }), editorGroups_.end());
    if (editorGroups_.empty()) editorGroups_.push_back({std::min(activeTab_, tabs_.size() - 1)});
    if (activeGroup_ >= editorGroups_.size()) activeGroup_ = editorGroups_.size() - 1;
    editorGroups_[activeGroup_].tab = activeTab_;
}

void Application::collapseEditorGroupsTo(size_t tabIndex) {
    if (tabIndex >= tabs_.size()) return;
    editorGroups_.clear();
    editorGroups_.push_back({tabIndex});
    activeGroup_ = 0;
}

void Application::addEditorGroupForTab(size_t tabIndex) {
    if (tabIndex >= tabs_.size()) return;
    saveCurrentTab();
    normalizeEditorGroups();
    for (size_t i = 0; i < editorGroups_.size(); ++i) {
        if (editorGroups_[i].tab == tabIndex) {
            activeGroup_ = i;
            loadTab(tabIndex);
            return;
        }
    }
    editorGroups_.push_back({tabIndex});
    activeGroup_ = editorGroups_.size() - 1;
    loadTab(tabIndex);
}

void Application::switchToTab(size_t index) {
    if (index >= tabs_.size() || index == activeTab_) return;
    if (pluginQuickPanel_.active) finishPluginQuickPanel(-1);
    closeAllPopups();
    saveCurrentTab(); loadTab(index); normalizeEditorGroups(); saveSession();
}

void Application::closeTabNow(size_t index) {
    if (index >= tabs_.size()) return;
    size_t oldActiveGroup = activeGroup_;
    size_t oldGroupCount = editorGroups_.size();
    bool pluginTab = tabs_[index].pluginOwned || tabs_[index].filePath.rfind("plugin://view/", 0) == 0;
    if (pluginTab) {
        try {
            int id = std::stoi(tabs_[index].filePath.substr(std::string("plugin://view/").size()));
            closedPluginViewIds_.insert(id);
            notifyPluginViewClosed(id);
        } catch (...) {}
    }
    if (!pluginTab) {
        std::string eventKey = pluginEventKey(index);
        if (eventKey == pluginActiveKey_) pluginActiveKey_.clear();
        pluginSeenKeys_.erase(eventKey);
        pluginRegions_.erase(eventKey);
        firePluginEvent("on_close", eventKey, false);
    }
    if (!pluginTab && !tabs_[index].filePath.empty()) {
        if (index == activeTab_) saveCurrentTab();
        const auto& closing = tabs_[index];
        if (!closing.preview && !closing.binaryView && !closing.largeFileGuarded) writeUndoStore(closing, undoStoreFile(closing.filePath));
        closedTabStack_.push_back(tabs_[index].filePath);
        if (closedTabStack_.size() > 10) closedTabStack_.erase(closedTabStack_.begin());
    }
    tabs_.erase(tabs_.begin() + index);
    if (tabs_.empty()) {
        editorGroups_.clear();
        activeGroup_ = 0;
        newBuffer();
        return;
    }

    size_t fallbackTab = activeTab_;
    if (fallbackTab > index) --fallbackTab;
    else if (fallbackTab == index) fallbackTab = std::min(index, tabs_.size() - 1);
    if (fallbackTab >= tabs_.size()) fallbackTab = tabs_.size() - 1;

    std::vector<EditorGroup> groups;
    groups.reserve(editorGroups_.size());
    size_t mappedActiveGroup = (size_t)-1;
    for (size_t gi = 0; gi < editorGroups_.size(); ++gi) {
        EditorGroup group = editorGroups_[gi];
        bool closingGroupTab = group.tab == index;
        if (closingGroupTab && oldGroupCount > 1) continue;
        if (group.tab > index) --group.tab;
        else if (closingGroupTab) group.tab = fallbackTab;
        if (group.tab >= tabs_.size()) group.tab = tabs_.size() - 1;
        if (gi == oldActiveGroup) mappedActiveGroup = groups.size();
        groups.push_back(group);
    }
    if (groups.empty()) groups.push_back({fallbackTab});
    editorGroups_ = std::move(groups);
    activeGroup_ = mappedActiveGroup != (size_t)-1 ? mappedActiveGroup : std::min(oldActiveGroup, editorGroups_.size() - 1);
    activeTab_ = editorGroups_[activeGroup_].tab;
    normalizeEditorGroups();
    loadTab(activeTab_);
    saveSession();
}

bool Application::importDetachedTabFromFile(const std::string& path) {
    tabDropPreview_ = false;
    tabDropPreviewX_ = -1.f;
    tabDropPreviewLabel_.clear();
    if (path.empty() || !fs::exists(path)) return false;
    try {
        std::ifstream in(path, std::ios::binary);
        if (!in) return false;
        nlohmann::json data;
        in >> data;
        in.close();
        std::string incomingSidebarRoot = data.value("sidebar_root", "");
        TabBuffer incoming = tabFromDetachedJson(data);
        for (size_t i = 0; i < tabs_.size(); ++i) {
            std::error_code ec;
            if (!incoming.filePath.empty() && !tabs_[i].filePath.empty() && fs::equivalent(incoming.filePath, tabs_[i].filePath, ec)) {
                switchToTab(i);
                fs::remove(path, ec);
                return !fs::exists(path);
            }
        }
        saveCurrentTab();
        tabs_.push_back(std::move(incoming));
        activeTab_ = tabs_.size() - 1;
        loadTab(activeTab_);
        normalizeEditorGroups();
        if (sidebarRoot_.empty() && !incomingSidebarRoot.empty() && fs::is_directory(incomingSidebarRoot)) loadFolder(incomingSidebarRoot);
        updateTitle();
        std::error_code ec;
        fs::remove(path, ec);
        saveSession();
        return !fs::exists(path);
    } catch (...) {
        return false;
    }
}

void Application::closeTab(size_t index) {
    saveCurrentTab();
    if (index >= tabs_.size()) return;
    if (tabs_[index].pluginOwned || tabs_[index].filePath.rfind("plugin://view/", 0) == 0) { closeTabNow(index); return; }
    if (tabs_[index].dirty) { closeConfirmOpen_ = true; closeConfirmIndex_ = index; return; }
    closeTabNow(index);
}

void Application::reopenClosedTab() {
    while (!closedTabStack_.empty()) {
        std::string path = closedTabStack_.back();
        closedTabStack_.pop_back();
        if (fs::exists(path)) { openFile(path); return; }
    }
}

bool Application::detachTabToExistingWindow(size_t index) {
#ifdef _WIN32
    if (index >= tabs_.size()) return false;
    int globalX = 0, globalY = 0;
    SDL_GetGlobalMouseState(&globalX, &globalY);
    HWND own = reinterpret_cast<HWND>(nativeWindowHandle_);
    MorenoDropTargetSearch search{};
    search.point = POINT{globalX, globalY};
    search.own = own;
    EnumWindows(findMorenoDropTargetProc, reinterpret_cast<LPARAM>(&search));
    HWND target = search.found;
    if (!target) return false;

    fs::path detachDir = fs::path(paths_.localDir) / "DetachedTabs";
    fs::create_directories(detachDir);
    DWORD senderPid = GetCurrentProcessId();
    DWORD handoffId = SDL_GetTicks();
    fs::path handoff = detachDir / (std::to_string(senderPid) + "-" + std::to_string(handoffId) + "-merge.json");
    {
        std::ofstream out(handoff, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        auto data = detachedJsonFromTab(tabs_[index]);
        if (!sidebarRoot_.empty()) data["sidebar_root"] = sidebarRoot_;
        out << data.dump();
    }

    if (!PostMessageA(target, MorenoTabDropReadyMessage, static_cast<WPARAM>(senderPid), static_cast<LPARAM>(handoffId))) {
        std::error_code ec;
        fs::remove(handoff, ec);
        return false;
    }
    return true;
#endif
    return false;
}

// Turns the idle spare window into a normal one showing the handed-over tab.
void Application::activateWarmSpare(const std::string& handoff, int x, int y) {
    warmIdle_ = false;
    tabs_.clear();
    selections_.clear();
    try {
        std::ifstream in(handoff, std::ios::binary);
        nlohmann::json data;
        in >> data;
        in.close();
        tabs_.push_back(tabFromDetachedJson(data));
        activeTab_ = 0;
        loadTab(0);
        std::error_code ec;
        fs::remove(handoff, ec);
    } catch (...) {
        newBuffer();
    }
#ifdef _WIN32
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoA(MonitorFromPoint(POINT{x, y}, MONITOR_DEFAULTTONEAREST), &monitor);
    int wx = std::clamp(x - 140, (int)monitor.rcWork.left, std::max((int)monitor.rcWork.left, (int)monitor.rcWork.right - 400));
    int wy = std::clamp(y - 20, (int)monitor.rcWork.top, std::max((int)monitor.rcWork.top, (int)monitor.rcWork.bottom - 220));
    SDL_SetWindowPosition(window_, wx, wy);
#else
    (void)x; (void)y;
#endif
    updateTitle();
    showWindowPending_ = true;
    pluginHostStartPending_ = true;
    warmNextSpareCheck_ = SDL_GetTicks() + 1500;
}

bool Application::detachTabToNewWindow(size_t index) {
    saveCurrentTab();
    if (index >= tabs_.size()) return false;
    auto& tab = tabs_[index];
    if (tab.pluginOwned || tab.filePath.rfind("plugin://view/", 0) == 0) {
        consoleBuffer_ += "[tabs] Cannot tear out plugin-owned tabs yet\n";
        return false;
    }
    if (detachTabToExistingWindow(index)) {
        if (tabs_.size() == 1) {
            running_ = false;
            return true;
        }
        closeTabNow(index);
        return true;
    }
    fs::path exe = fs::path(paths_.exeDir) / "moreno_text.exe";
    if (!fs::exists(exe)) return false;
    fs::path detachDir = fs::path(paths_.localDir) / "DetachedTabs";
    fs::create_directories(detachDir);
    fs::path handoff = detachDir / (std::to_string(SDL_GetTicks()) + "-" + std::to_string(index) + ".json");
    {
        std::ofstream out(handoff, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        auto data = detachedJsonFromTab(tab);
        if (!sidebarRoot_.empty()) data["sidebar_root"] = sidebarRoot_;
        out << data.dump();
    }
#ifdef _WIN32
    int releaseX = 0, releaseY = 0;
    SDL_GetGlobalMouseState(&releaseX, &releaseY);
    if (!claimWarmSpare(handoff.string(), releaseX, releaseY)) {
    std::string command = "\"" + exe.string() + "\" --detached-tab \"" + handoff.string() + "\" --position " + std::to_string(releaseX) + " " + std::to_string(releaseY);
    STARTUPINFOA si = {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_SHOWNORMAL;
    PROCESS_INFORMATION pi = {};
    std::vector<char> cmd(command.begin(), command.end());
    cmd.push_back('\0');
    BOOL ok = CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, paths_.exeDir.c_str(), &si, &pi);
    if (!ok) return false;
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    }
#elif defined(__APPLE__) || defined(__linux__)
    std::string command = "\"" + exe.string() + "\" --detached-tab \"" + handoff.string() + "\" &";
    if (std::system(command.c_str()) != 0) return false;
#else
    return false;
#endif
    if (tabs_.size() == 1) {
        running_ = false;
        return true;
    }
    closeTabNow(index);
    return true;
}

void Application::drawTabBar(FontAtlas& font, float windowW, float titlebarH) {
    UiTheme::ChromeScope chromeScope;
    if (!tabsVisible_) return;
    float tabScale = std::clamp((float)tabFontSize_ / 14.f, 0.5f, 1.5f);
    auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
        solidVerts_.insert(solidVerts_.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
    };
    float barY = titlebarH;
    float tabTextY = barY + (tabBarH_ - font.lineHeight() * tabScale) * 0.5f + std::clamp(3.f * tabScale, 2.f, 4.f);
    constexpr float tabStripInset = 8.f;
    constexpr float scrollBtnW = 22.f;
    constexpr float allFilesW = 28.f;
    float menuX = std::max(tabStripInset, windowW - allFilesW);
    float initialVisibleW = std::max(0.f, menuX - tabStripInset);
    ar(0, barY, windowW, barY + tabBarH_, UiTheme::instance().tabBar.r, UiTheme::instance().tabBar.g, UiTheme::instance().tabBar.b, 1.f);
    constexpr float tabTextPadL = 10.f;
    constexpr float tabActionPadR = 8.f;
    constexpr float tabActionW = 26.f;
    constexpr float tabTextGap = 8.f;
    auto tabWidthForLabel = [&](const std::string& label) {
        return std::max(font.measureText(label) * tabScale + tabTextPadL + tabTextGap + tabActionW + tabActionPadR, 58.f);
    };
    auto roundedTab = [&](float x0, float x1, float r, float g, float b, float a, bool active) {
        float y0 = barY + 3.f;
        float y1 = barY + tabBarH_;
        ar(x0 + 8.f, y0, x1 - 8.f, y0 + 1.f, r, g, b, a);
        ar(x0 + 5.f, y0 + 1.f, x1 - 5.f, y0 + 2.f, r, g, b, a);
        ar(x0 + 4.f, y0 + 2.f, x1 - 4.f, y0 + 3.f, r, g, b, a);
        ar(x0 + 3.f, y0 + 3.f, x1 - 3.f, y0 + 4.f, r, g, b, a);
        ar(x0 + 2.f, y0 + 4.f, x1 - 2.f, y0 + 5.f, r, g, b, a);
        ar(x0 + 1.f, y0 + 5.f, x1 - 1.f, y0 + 7.f, r, g, b, a);
        ar(x0, y0 + 7.f, x1, y1 - 7.f, r, g, b, a);
        ar(x0 - 1.f, y1 - 7.f, x1 + 1.f, y1 - 5.f, r, g, b, a);
        ar(x0 - 2.f, y1 - 5.f, x1 + 2.f, y1 - 4.f, r, g, b, a);
        ar(x0 - 3.f, y1 - 4.f, x1 + 3.f, y1 - 3.f, r, g, b, a);
        ar(x0 - 4.f, y1 - 3.f, x1 + 4.f, y1 - 2.f, r, g, b, a);
        ar(x0 - 5.f, y1 - 2.f, x1 + 5.f, y1 - 1.f, r, g, b, a);
        ar(x0 - 8.f, y1 - 1.f, x1 + 8.f, y1, r, g, b, a);
        if (active) {
            ar(x0 + 8.f, y0, x1 - 8.f, y0 + 1.f, std::min(r + 0.08f, 1.f), std::min(g + 0.08f, 1.f), std::min(b + 0.08f, 1.f), 0.65f);
            ar(x0 - 8.f, y1 - 1.f, x1 + 8.f, y1, r, g, b, a);
        }
    };
    float totalTabsW = 0.f;
    for (auto& tab : tabs_) {
        if (tab.preview) continue;
        std::string label = tab.fileName.empty() ? "untitled" : tab.fileName;
        totalTabsW += tabWidthForLabel(label);
    }
    bool hasOverflow = totalTabsW > initialVisibleW;
    float scrollAreaW = hasOverflow ? scrollBtnW * 2.f : 0.f;
    float scrollAreaX = tabStripInset;
    float tabAreaX = tabStripInset + scrollAreaW;
    float visibleW = std::max(0.f, menuX - tabAreaX);
    float maxTabScroll = totalTabsW > visibleW ? totalTabsW - visibleW : 0.f;
    if (tabScrollX_ > maxTabScroll) tabScrollX_ = maxTabScroll;
    if (tabScrollX_ < 0.f) tabScrollX_ = 0.f;
    if (tabScrollEnsured_ != activeTab_ && activeTab_ < tabs_.size()) {   // bring a newly active tab into the strip
        tabScrollEnsured_ = activeTab_;
        float off = 0.f, aw = 0.f;
        for (size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i].preview) continue;
            float w = tabWidthForLabel(tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName);
            if (i == activeTab_) { aw = w; break; }
            off += w;
        }
        if (aw > 0.f) {
            if (off < tabScrollX_) tabScrollX_ = off;
            else if (off + aw > tabScrollX_ + visibleW) tabScrollX_ = off + aw - visibleW;
            tabScrollX_ = std::clamp(tabScrollX_, 0.f, maxTabScroll);
        }
    }
    float tx = tabAreaX - tabScrollX_;
    struct TabDrawLabel { size_t index; float x; std::string text; };
    std::vector<TabDrawLabel> labels;
    labels.reserve(tabs_.size());
    for (size_t i = 0; i < tabs_.size(); ++i) {
        if (tabs_[i].preview) continue;
        std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
        float tw = tabWidthForLabel(label);
        if (tx + tw < tabAreaX) { tx += tw; continue; }
        if (tx > menuX) break;
        bool groupedTab = false;
        for (auto& group : editorGroups_) if (group.tab == i) { groupedTab = true; break; }
        if (i != activeTab_ && selectedTabs_.count(i)) {
            roundedTab(tx, tx + tw, UIC(0.27f, 0.33f, 0.46f), 0.85f, false);
        } else if (i != activeTab_ && groupedTab) {
            roundedTab(tx, tx + tw, UIC(0.23f, 0.24f, 0.27f), 0.75f, false);
        } else if (i != activeTab_ && i == tabHoverIndex_) {
            roundedTab(tx, tx + tw, UIC(0.24f, 0.25f, 0.28f), 0.55f, false);
        }
        labels.push_back({i, tx, label});
        tx += tw;
    }
    for (const auto& label : labels) {
        if (label.index != activeTab_) continue;
        auto bg = syntax_->backgroundColor();
        roundedTab(label.x, label.x + tabWidthForLabel(label.text), bg.r, bg.g, bg.b, 1.f, true);
        break;
    }
    if (hasOverflow) {
        for (int i = 0; i < 2; ++i) {
            float x = scrollAreaX + i * scrollBtnW;
            ar(x, barY, x + scrollBtnW, barY + tabBarH_, UIC(0.21f, 0.21f, 0.24f), 1.f);
        }
    }
    auto flushTabSolids = [&] {
        if (solidVerts_.empty()) return;
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, solidVerts_.size()*sizeof(float), solidVerts_.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(solidVerts_.size()/8));
        glBindVertexArray(0); GLRenderer::setDrawMode(0); solidVerts_.clear();
    };
    flushTabSolids();
    if (tabDropPreview_) {
        float previewX = std::clamp(tabDropPreviewX_, tabAreaX, menuX);
        for (const auto& label : labels) {
            float tabRight = label.x + tabWidthForLabel(label.text);
            if (previewX < label.x + (tabRight - label.x) * 0.5f) { previewX = label.x; break; }
            previewX = tabRight;
        }
        ar(previewX - 2.f, barY + 4.f, previewX + 2.f, barY + tabBarH_ - 2.f, 0.34f, 0.68f, 1.f, 1.f);
        ar(previewX - 5.f, barY + 3.f, previewX + 5.f, barY + 6.f, 0.52f, 0.78f, 1.f, 1.f);
        flushTabSolids();
    }
    for (auto& label : labels) {
        float lx = label.x;
        float textBright = (label.index == activeTab_) ? 0.85f : 0.55f;
        float textY = tabTextY;
        float tw = tabWidthForLabel(label.text);
        float actionCenterX = lx + tw - tabActionPadR - tabActionW * 0.5f;
        bool closeHover = label.index == tabHoverIndex_ && mouseX_ >= (int)(actionCenterX - 10.f) && mouseX_ <= (int)(actionCenterX + 10.f) &&
            mouseY_ >= (int)(barY + 6.f) && mouseY_ <= (int)(barY + tabBarH_ - 4.f);
        float textClipRight = actionCenterX - tabTextGap;
        float clipLeft = std::max(lx + tabTextPadL, tabAreaX);
        float clipRight = std::min(textClipRight, menuX);
        if (clipRight > clipLeft) {
            font.drawTextScaledClipped(label.text, lx + tabTextPadL, textY, tabScale, clipLeft, clipRight, textBright, textBright, textBright+0.05f, 1.f);
        }
        bool pluginTab = tabs_[label.index].pluginOwned || tabs_[label.index].filePath.rfind("plugin://view/", 0) == 0;
        if (true) {
            float closeBrightness = closeHover ? 0.82f : (pluginTab ? 0.64f : 0.48f);
            font.drawTextScaled("\xc3\x97", actionCenterX - 4.5f, textY - 0.5f, tabScale * 1.15f, closeBrightness, closeBrightness, closeBrightness + 0.03f, 1.f);
        } else {
            if (tabs_[label.index].dirty) font.drawTextScaled("\xe2\x80\xa2", actionCenterX - 4.f, textY + 1.f, tabScale, 0.95f, 0.72f, 0.27f, 1.f);
        }
    }
    flushTabSolids();
    float controlY = tabTextY;
    tabChevronX_ = std::max(0.f, windowW - 260.f - 4.f);
    if (hasOverflow) {
        float leftBright = tabScrollX_ > 0.f ? 0.78f : 0.38f;
        float rightBright = tabScrollX_ < maxTabScroll ? 0.78f : 0.38f;
        float cy = barY + tabBarH_ * 0.5f + 1.f, lcx = scrollAreaX + scrollBtnW * 0.5f, rcx = scrollAreaX + scrollBtnW * 1.5f;
        solidVerts_.insert(solidVerts_.end(), {
            lcx + 3.f, cy - 5.f, 0,0, leftBright, leftBright, leftBright + 0.03f, 1.f,
            lcx + 3.f, cy + 5.f, 0,0, leftBright, leftBright, leftBright + 0.03f, 1.f,
            lcx - 3.f, cy,       0,0, leftBright, leftBright, leftBright + 0.03f, 1.f,
            rcx - 3.f, cy - 5.f, 0,0, rightBright, rightBright, rightBright + 0.03f, 1.f,
            rcx - 3.f, cy + 5.f, 0,0, rightBright, rightBright, rightBright + 0.03f, 1.f,
            rcx + 3.f, cy,       0,0, rightBright, rightBright, rightBright + 0.03f, 1.f});
        flushTabSolids();
    }
    bool allFilesHover = mouseX_ >= (int)menuX && mouseX_ < (int)windowW && mouseY_ >= (int)barY && mouseY_ < (int)(barY + tabBarH_);
    ar(menuX + 3.f, barY + 5.f, windowW - 3.f, barY + tabBarH_ - 5.f,
       UIC(allFilesHover || tabDropdownOpen_ ? 0.31f : 0.25f, allFilesHover || tabDropdownOpen_ ? 0.34f : 0.25f, allFilesHover || tabDropdownOpen_ ? 0.40f : 0.28f), 1.f);
    float arrowX = menuX + allFilesW * 0.5f;
    ThemeColor arrowC = UiTheme::instance().m(0.76f, 0.79f, 0.85f);
    solidVerts_.insert(solidVerts_.end(), {arrowX - 5.f,controlY + 3.f,0,0,arrowC.r,arrowC.g,arrowC.b,1, arrowX + 5.f,controlY + 3.f,0,0,arrowC.r,arrowC.g,arrowC.b,1, arrowX,controlY + 8.f,0,0,arrowC.r,arrowC.g,arrowC.b,1});
    flushTabSolids();
    if (!tabDropdownOpen_ && mouseX_ >= (int)menuX && mouseX_ < (int)windowW && mouseY_ >= (int)barY && mouseY_ < (int)(barY + tabBarH_)) {
        std::string tip = "All Files";
        float tipW = font.measureText(tip) * tabScale + 18.f;
        float tipH = 24.f;
        float tipX = std::clamp(menuX - tipW + allFilesW, 4.f, std::max(4.f, windowW - tipW - 4.f));
        float tipY = barY + tabBarH_ + 4.f;
        ar(tipX, tipY, tipX + tipW, tipY + tipH, UIC(0.12f, 0.12f, 0.14f), 0.96f);
        flushTabSolids();
        font.drawTextScaled(tip, tipX + 9.f, tipY + 5.f, tabScale, 0.84f, 0.84f, 0.87f, 1.f);
    }
    if (tabDropdownOpen_ && !deferPopupDraw_) {
        float popW = 260.f, itemH = 24.f, popH = tabs_.size() * itemH + 4.f, popX = tabChevronX_, popY = barY + tabBarH_;;
        std::vector<float> pv;
        auto pr = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            pv.insert(pv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        pr(popX, popY, popX + popW, popY + popH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
        if (tabDropdownHover_ >= 0 && tabDropdownHover_ < (int)tabs_.size())
            pr(popX + 2, popY + 2 + tabDropdownHover_ * itemH, popX + popW - 2, popY + 2 + (tabDropdownHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, pv.size()*sizeof(float), pv.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(pv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
        for (size_t i = 0; i < tabs_.size(); ++i) {
            std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
            if (tabs_[i].dirty) label += "\xe2\x80\xa2";
            float b = i == activeTab_ ? 0.95f : 0.70f;
            font.drawText(label, popX + 10.f, popY + 6.f + i * itemH, b, b, b + 0.03f, 1.f);
        }
    }
    if (tabContextOpen_ && !deferPopupDraw_) {
        int itemCount = tabContextIndex_ != activeTab_ ? 14 : 13;
        float itemH = 24.f, popW = tabContextMenuWidth(font), popH = 4.f + itemCount * itemH;
        std::vector<float> cv;
        auto cr = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            cv.insert(cv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        cr(tabContextX_, tabContextY_, tabContextX_ + popW, tabContextY_ + popH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
        if (tabContextHover_ >= 0 && kTabContextItems[tabContextHover_][0]) cr(tabContextX_ + 2, tabContextY_ + 2 + tabContextHover_ * itemH, tabContextX_ + popW - 2, tabContextY_ + 2 + (tabContextHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, cv.size()*sizeof(float), cv.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(cv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
        for (int i = 0; i < itemCount; ++i) {
            if (!kTabContextItems[i][0]) { std::vector<float> sv; cr(tabContextX_ + 8.f, tabContextY_ + 13.f + i * itemH, tabContextX_ + popW - 8.f, tabContextY_ + 14.f + i * itemH, UIC(0.3f, 0.3f, 0.33f), 1.f); continue; }
            bool greyed = (i == 2 && tabContextIndex_ >= tabs_.size() - 1) || (i == 3 && tabContextIndex_ == 0);
            float alpha = greyed ? 0.4f : 1.f;
            font.drawText(kTabContextItems[i], tabContextX_ + 10.f, tabContextY_ + 6.f + i * itemH, 0.78f * alpha, 0.78f * alpha, 0.82f * alpha, alpha);
        }
    }
}

bool Application::handleTabBarEvent(const SDL_Event& e, float windowW, float titlebarH) {
    if (!tabsVisible_) return false;
    float tabScale = std::clamp((float)tabFontSize_ / 14.f, 0.5f, 1.5f);
    float barY = titlebarH;
    constexpr float tabStripInset = 8.f;
    constexpr float scrollBtnW = 22.f;
    constexpr float allFilesW = 28.f;
    float menuX = std::max(tabStripInset, windowW - allFilesW);
    float initialVisibleW = std::max(0.f, menuX - tabStripInset);
    constexpr float tabTextPadL = 10.f;   // must match drawTabBar, or hit tests drift further off with every tab
    constexpr float tabActionPadR = 8.f;
    constexpr float tabActionW = 26.f;
    constexpr float tabTextGap = 8.f;
    auto tabWidthForLabel = [&](const std::string& label) {
        return std::max(uiFontAtlas().measureText(label) * tabScale + tabTextPadL + tabTextGap + tabActionW + tabActionPadR, 58.f);
    };
    float totalTabsW = 0.f;
    for (auto& tab : tabs_) {
        if (tab.preview) continue;
        std::string label = tab.fileName.empty() ? "untitled" : tab.fileName;
        totalTabsW += tabWidthForLabel(label);
    }
    bool hasOverflow = totalTabsW > initialVisibleW;
    float scrollAreaW = hasOverflow ? scrollBtnW * 2.f : 0.f;
    float scrollAreaX = tabStripInset;
    float tabAreaX = tabStripInset + scrollAreaW;
    float visibleW = std::max(0.f, menuX - tabAreaX);
    float maxTabScroll = totalTabsW > visibleW ? totalTabsW - visibleW : 0.f;
    if (consoleOpen_ && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
        int wh; SDL_GetWindowSize(window_, nullptr, &wh);
        float sbH = statusbar_->height();
        float consoleTop = (float)wh - sbH - consoleH_;
        if ((float)e.button.y >= consoleTop - 4.f && (float)e.button.y <= consoleTop + 4.f) { consoleResizing_ = true; return true; }
    }
    if (consoleResizing_ && e.type == SDL_MOUSEMOTION) {
        int wh; SDL_GetWindowSize(window_, nullptr, &wh);
        float sbH = statusbar_->height();
        float newH = (float)wh - sbH - (float)e.motion.y;
        consoleH_ = std::clamp(newH, 60.f, (float)wh * 0.75f);
        return true;
    }
    if (consoleResizing_ && e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) { consoleResizing_ = false; return true; }
    if (e.type == SDL_MOUSEMOTION && (tabDragging_ || tabDragPending_)) {
        if (tabDragPending_) {
            float dx = (float)e.motion.x - tabDragStartX_, dy = (float)e.motion.y - tabDragStartY_;
            if (dx * dx + dy * dy <= 16.f) return true;
            tabDragPending_ = false;
            tabDragging_ = true;
            SDL_CaptureMouse(SDL_TRUE);
        }
        if (tabDragIndex_ < tabs_.size()) {
#ifdef _WIN32
            sendMorenoTabDropPreview(reinterpret_cast<HWND>(nativeWindowHandle_));
#endif
        }
        float dx = (float)e.motion.x - tabDragStartX_;
        if (std::abs(dx) > 4.f) {
            float dropX = (float)e.motion.x - tabAreaX + tabScrollX_;
            float tx = 0.f;
            size_t newIdx = tabs_.size();
            for (size_t i = 0; i < tabs_.size(); ++i) {
                std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
                float tw = tabWidthForLabel(label);
                if (dropX < tx + tw / 2.f) { newIdx = i; break; }
                tx += tw;
            }
            if (newIdx != tabDragIndex_ && newIdx < tabs_.size()) {
                auto tab = std::move(tabs_[tabDragIndex_]);
                tabs_.erase(tabs_.begin() + tabDragIndex_);
                if (newIdx > tabDragIndex_) --newIdx;
                tabs_.insert(tabs_.begin() + newIdx, std::move(tab));
                activeTab_ = newIdx;
                tabDragIndex_ = newIdx;
                tabDragStartX_ = (float)e.motion.x;
            }
        }
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 && tabDragPending_) { tabDragPending_ = false; return true; }
    if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1 && tabDragging_) {
        bool tearOut = e.button.y < (int)(barY - 24.f) || e.button.y > (int)(barY + tabBarH_ + 80.f);
        size_t dragged = tabDragIndex_;
        tabDragging_ = false;
        SDL_CaptureMouse(SDL_FALSE);
        hidePopupWindow();
        saveCurrentTab();
        if (detachTabToExistingWindow(dragged)) {
            if (tabs_.size() == 1) running_ = false;
            else closeTabNow(dragged);
            return true;
        }
        if (tearOut) detachTabToNewWindow(dragged);
        return true;
    }
    if (e.type == SDL_MOUSEMOTION) {
        float mx = (float)e.motion.x, my = (float)e.motion.y;
        int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
        float barY = titlebar_->height();
        float localMenuX = std::max(tabStripInset, (float)ww - allFilesW);
        float localInitialVisibleW = std::max(0.f, localMenuX - tabStripInset);
        float localTotalTabsW = 0.f;
        for (auto& tab : tabs_) {
            if (tab.preview) continue;
            std::string label = tab.fileName.empty() ? "untitled" : tab.fileName;
            localTotalTabsW += tabWidthForLabel(label);
        }
        bool localOverflow = localTotalTabsW > localInitialVisibleW;
        float localTabAreaX = tabStripInset + (localOverflow ? scrollBtnW * 2.f : 0.f);
        if (my >= barY && my < barY + tabBarH_ && mx >= localTabAreaX && mx < localMenuX) {
            float tx = localTabAreaX - tabScrollX_;
            tabHoverIndex_ = (size_t)-1;
            for (size_t i = 0; i < tabs_.size(); ++i) {
                if (tabs_[i].preview) continue;
                std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
                float tw = tabWidthForLabel(label);
                if (mx >= tx && mx < tx + tw) { tabHoverIndex_ = i; break; }
                tx += tw;
            }
        } else { tabHoverIndex_ = (size_t)-1; }
    }
    if (e.type == SDL_MOUSEMOTION && tabContextOpen_) {
        float mx = (float)e.motion.x, my = (float)e.motion.y, itemH = 24.f, popW = tabContextMenuWidth(fontAtlas());
        int itemCount = tabContextIndex_ != activeTab_ ? 14 : 13;
        float popH = 4.f + itemCount * itemH;
        tabContextHover_ = (mx >= tabContextX_ && mx <= tabContextX_ + popW && my >= tabContextY_ && my <= tabContextY_ + popH) ? (int)((my - tabContextY_ - 2.f) / itemH) : -1;
        if (tabContextHover_ == 7 || tabContextHover_ == 9 || tabContextHover_ == 12) tabContextHover_ = -1;
        return true;
    }
    if (e.type == SDL_MOUSEMOTION && tabDropdownOpen_) {
        float mx = (float)e.motion.x, my = (float)e.motion.y;
        float popW = 260.f, itemH = 24.f, popX = tabChevronX_, popY = barY + tabBarH_;
        tabDropdownHover_ = (mx >= popX && mx <= popX + popW && my >= popY && my <= popY + tabs_.size() * itemH + 4.f) ? (int)((my - popY - 2.f) / itemH) : -1;
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && (e.button.button == 1 || e.button.button == 2 || e.button.button == 3)) {
        float mx = (float)e.button.x, my = (float)e.button.y;
        if (tabContextOpen_) {
            float itemH = 24.f, popW = tabContextMenuWidth(fontAtlas());
            int itemCount = tabContextIndex_ != activeTab_ ? 14 : 13;
            float popH = 4.f + itemCount * itemH;
            if (mx >= tabContextX_ && mx <= tabContextX_ + popW && my >= tabContextY_ && my <= tabContextY_ + popH) {
                int idx = (int)((my - tabContextY_ - 2.f) / itemH);
                if (idx == 0 && selectedTabs_.size() > 1 && selectedTabs_.count(tabContextIndex_)) {
                    std::vector<size_t> doomed(selectedTabs_.begin(), selectedTabs_.end());
                    selectedTabs_.clear();
                    for (size_t k = doomed.size(); k-- > 0;) if (doomed[k] < tabs_.size()) closeTab(doomed[k]);
                }
                else if (idx == 0) closeTab(tabContextIndex_);
                else if (idx == 1) { for (size_t i = tabs_.size(); i-- > 0;) if (i != tabContextIndex_) { if (tabs_[i].dirty) closeTab(i); else closeTabNow(i); if (closeConfirmOpen_) break; } }
                else if (idx == 2 && tabContextIndex_ < tabs_.size() - 1) { for (size_t i = tabs_.size(); i-- > tabContextIndex_ + 1;) { if (tabs_[i].dirty) closeTab(i); else closeTabNow(i); if (closeConfirmOpen_) break; } }
                else if (idx == 3 && tabContextIndex_ > 0) { for (size_t i = tabContextIndex_; i-- > 0;) { if (tabs_[i].dirty) closeTab(i); else closeTabNow(i); if (closeConfirmOpen_) break; } }
                else if (idx == 4) { for (size_t i = tabs_.size(); i-- > 0;) if (!tabs_[i].dirty) closeTabNow(i); }
                else if (idx == 5) { for (size_t i = tabs_.size(); i-- > tabContextIndex_ + 1;) if (!tabs_[i].dirty) closeTabNow(i); }
                else if (idx == 6) { for (size_t i = tabs_.size(); i-- > 0;) if (!tabs_[i].filePath.empty() && !fs::exists(tabs_[i].filePath)) closeTabNow(i); }
                else if (idx == 8) cloneTab(tabContextIndex_);
                else if (idx == 10) newBuffer();
                else if (idx == 11) openFileDialog();
                else if (idx == 13 && tabContextIndex_ != activeTab_) diffWithTab(tabContextIndex_);
                tabContextOpen_ = false; return true;
            }
            tabContextOpen_ = false;
            return true;
        }
        if (tabDropdownOpen_) {
            float popW = 260.f, itemH = 24.f, popX = tabChevronX_, popY = barY + tabBarH_;
            if (mx >= popX && mx <= popX + popW && my >= popY && my <= popY + tabs_.size() * itemH + 4.f) {
                int idx = (int)((my - popY - 2.f) / itemH);
                if (idx >= 0 && idx < (int)tabs_.size()) {
                    collapseEditorGroupsTo((size_t)idx);
                    switchToTab((size_t)idx);
                }
                tabDropdownOpen_ = false; return true;
            }
            tabDropdownOpen_ = false;
            return true;
        }
        if (my < barY || my >= barY + tabBarH_) return false;
        if (hasOverflow && mx >= scrollAreaX && mx < scrollAreaX + scrollAreaW) {
            int btn = (int)((mx - scrollAreaX) / scrollBtnW);
            if (btn == 0) tabScrollX_ -= 80.f;
            else if (btn == 1) tabScrollX_ += 80.f;
            if (tabScrollX_ < 0.f) tabScrollX_ = 0.f;
            if (tabScrollX_ > maxTabScroll) tabScrollX_ = maxTabScroll;
            return true;
        }
        if (mx >= menuX) {
            tabDropdownOpen_ = !tabDropdownOpen_;
            tabDropdownHover_ = -1;
            return true;
        }
        if (mx < tabAreaX || mx >= menuX) return false;
        float tx = tabAreaX - tabScrollX_;
        for (size_t i = 0; i < tabs_.size(); ++i) {
            if (tabs_[i].preview) continue;
            std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
            float tw = tabWidthForLabel(label);
            if (mx >= tx && mx < tx + tw) {
                if (e.button.button == 3) { tabContextOpen_ = true; tabContextIndex_ = i; tabContextX_ = mx; tabContextY_ = barY + tabBarH_ + 2.f; tabContextHover_ = -1; return true; }
                float actionCenter = tx + tw - tabActionPadR - tabActionW * 0.5f;
                if (e.button.button == 2 || (mx >= actionCenter - 12.f && mx <= actionCenter + 12.f)) { closeTab(i); return true; }
                bool ctrlClick = (SDL_GetModState() & KMOD_CTRL) != 0;
                if ((SDL_GetModState() & KMOD_SHIFT) && e.button.button == 1) { selectTabRange(activeTab_, i); return true; }
                if (!ctrlClick) selectedTabs_.clear();
                if (ctrlClick) {
                    addEditorGroupForTab(i);
                } else {
                    collapseEditorGroupsTo(i);
                    switchToTab(i);
                }
                if (!ctrlClick && e.button.button == 1) { tabDragPending_ = true; tabDragIndex_ = i; tabDragStartX_ = mx; tabDragStartY_ = my; }
                return true;
            }
            tx += tw;
        }
        return false;
    }
    return false;
}

// ── static data ──

const char* Application::syntaxLanguages[] = {
    "Automatic","Plain Text","ActionScript","ActionScript 2.0","AppleScript","ASP","Batch File","C","C#","C++",
    "Clojure","CMake","CSS","D","Dart","Diff","Dockerfile","DTD","Elixir","Erlang","Generic Config",
    "Git Config","Git Formats","Go","GraphQL","Graphviz","Groovy","GScript","GOption","Haskell","HTML",
    "INI","Java","JavaScript","JSON","Kotlin","KSP configuration","LaTeX","Lisp","Lua","Makefile",
    "Markdown","MATLAB","Objective-C","OCaml","Pascal","Perl","PHP","PowerShell","Python","R",
    "Rails","Regular Expression","reStructuredText","Ruby","Rust","Scala","ShellScript","SQL",
    "SublimeRC","Swift","TCL","Textile","TOML","TypeScript","XML","YAML"
};

std::vector<std::string> Application::syntaxLanguageNames() {
    std::vector<std::string> names;
    for (const char* name : syntaxLanguages) names.emplace_back(name);
    // real Sublime syntaxes that are not in the built-in list
    if (SyntaxLibrary::shared().ready()) {
        std::vector<std::string> extra;
        for (auto& syn : SyntaxLibrary::shared().all()) {
            if (syn->hidden() || syn->name().empty() || std::find(names.begin(), names.end(), syn->name()) != names.end()) continue;
            if (std::find(extra.begin(), extra.end(), syn->name()) == extra.end()) extra.push_back(syn->name());
        }
        std::sort(extra.begin(), extra.end());
        names.insert(names.end(), extra.begin(), extra.end());
    }
    return names;
}

struct PaletteCommandDef {
    const char* label;
    const char* shortcut;
};

static const PaletteCommandDef paletteCommands[] = {
    {"New File","Ctrl+N"},{"Open File","Ctrl+O"},{"Open Folder",""},{"Save","Ctrl+S"},{"Save As","Ctrl+Shift+S"},{"Save All",""},
    {"Close File","Ctrl+W"},{"Reopen Closed Tab","Ctrl+Shift+T"},{"Revert File",""},{"Undo","Ctrl+Z"},{"Redo","Ctrl+Y"},
    {"Cut","Ctrl+X"},{"Copy","Ctrl+C"},{"Paste","Ctrl+V"},{"Paste and Indent","Ctrl+Shift+V"},{"Select All","Ctrl+A"},
    {"Find","Ctrl+F"},{"Replace","Ctrl+H"},{"Goto Anything","Ctrl+P"},{"Toggle Side Bar","Ctrl+K Ctrl+B"},{"Toggle Minimap",""},
    {"Enter Full Screen","F11"},{"Toggle Word Wrap",""},
    {"Swap Line Up","Ctrl+Shift+Up"},{"Swap Line Down","Ctrl+Shift+Down"},{"Duplicate Line","Ctrl+Shift+D"},{"Delete Line","Ctrl+Shift+K"},{"Join Lines","Ctrl+Shift+J"},
    {"Toggle Line Comment","Ctrl+/"},{"Toggle Block Comment","Ctrl+Shift+/"},
    {"Upper Case","Ctrl+K Ctrl+U"},{"Lower Case","Ctrl+K Ctrl+L"},{"Title Case",""},{"Swap Case",""},
    {"Toggle Bookmark","Ctrl+F2"},{"Next Bookmark","F2"},{"Previous Bookmark","Shift+F2"},{"Clear All Bookmarks","Ctrl+Shift+F2"}
};

struct ExtraPaletteCommand {
    const char* label;
    const char* shortcut;
    void (*run)(Application&);
};

static const ExtraPaletteCommand extraPaletteCommands[] = {
    {"Indent Line","Ctrl+]",[](Application& a){ a.indentSelection(); }},
    {"Unindent Line","Ctrl+[",[](Application& a){ a.unindentSelection(); }},
    {"Reindent Lines","Ctrl+K Ctrl+]",[](Application& a){ a.reindent(); }},
    {"Insert Line Before","Ctrl+Shift+Enter",[](Application& a){ a.insertLineBefore(); }},
    {"Insert Line After","Ctrl+Enter",[](Application& a){ a.insertLineAfter(); }},
    {"Delete Word Forward","Ctrl+Delete",[](Application& a){ a.deleteWordForward(); }},
    {"Delete Word Backward","Ctrl+Backspace",[](Application& a){ a.deleteWordBackward(); }},
    {"Delete to End","Ctrl+K Ctrl+K",[](Application& a){ a.deleteToLineEnd(); }},
    {"Delete to Beginning","Ctrl+K Ctrl+Backspace",[](Application& a){ a.deleteToLineStart(); }},
    {"Transpose","Ctrl+T",[](Application& a){ a.transposeCharacters(); }},
    {"Sort Lines","F9",[](Application& a){ a.sortLines(false); }},
    {"Sort Lines (Case Sensitive)","Ctrl+F9",[](Application& a){ a.sortLines(true); }},
    {"Reverse Lines","",[](Application& a){ a.reverseLines(); }},
    {"Unique Lines","",[](Application& a){ a.uniqueLines(); }},
    {"Shuffle Lines","",[](Application& a){ a.shuffleLines(); }},
    {"Wrap Paragraph","Alt+Q",[](Application& a){ a.wrapParagraph(80); }},
    {"Convert Case: lowerCamelCase","",[](Application& a){ a.convertIdentifierCase(0); }},
    {"Convert Case: UpperCamelCase","",[](Application& a){ a.convertIdentifierCase(1); }},
    {"Convert Case: snake_case","",[](Application& a){ a.convertIdentifierCase(2); }},
    {"Convert Case: kebab-case","",[](Application& a){ a.convertIdentifierCase(3); }},
    {"Close Tag","Alt+.",[](Application& a){ a.closeTag(); }},
    {"Wrap Selection With Tag","Alt+Shift+W",[](Application& a){ a.wrapSelectionWithTag(); }},
    {"Set Mark","Ctrl+K Ctrl+Space",[](Application& a){ a.setMark(); }},
    {"Select to Mark","Ctrl+K Ctrl+A",[](Application& a){ a.selectToMark(); }},
    {"Delete to Mark","Ctrl+K Ctrl+W",[](Application& a){ a.deleteToMark(); }},
    {"Swap with Mark","Ctrl+K Ctrl+X",[](Application& a){ a.swapWithMark(); }},
    {"Yank","Ctrl+K Ctrl+Y",[](Application& a){ a.yank(); }},
    {"Fold","Ctrl+Shift+[",[](Application& a){ a.foldCurrent(); }},
    {"Unfold","Ctrl+Shift+]",[](Application& a){ a.unfoldCurrent(); }},
    {"Fold All","Ctrl+K Ctrl+1",[](Application& a){ a.commandFoldAll(); }},
    {"Unfold All","Ctrl+K Ctrl+J",[](Application& a){ a.commandUnfoldAll(); }},
    {"Fold Tag Attributes","Ctrl+K Ctrl+T",[](Application& a){ a.foldTagAttributes(); }},
    {"Select All Bookmarks","Alt+F2",[](Application& a){ a.selectAllBookmarks(); }},
    {"Find Next","F3",[](Application& a){ a.findNext(); }},
    {"Find Previous","Shift+F3",[](Application& a){ a.findPrevious(); }},
    {"Find All","Alt+F3",[](Application& a){ a.findAllUnder(); }},
    {"Quick Find","Ctrl+F3",[](Application& a){ a.findUnder(true); }},
    {"Quick Add Next","Ctrl+D",[](Application& a){ a.expandSelectionToWord(); }},
    {"Quick Skip Next","Ctrl+K Ctrl+D",[](Application& a){ a.quickSkipNext(); }},
    {"Use Selection for Find","Ctrl+E",[](Application& a){ a.useSelectionForFind(); }},
    {"Use Selection for Replace","Ctrl+Shift+E",[](Application& a){ a.useSelectionForReplace(); }},
    {"Replace Next","Ctrl+Shift+H",[](Application& a){ a.replaceNext(); }},
    {"Find in Files","Ctrl+Shift+F",[](Application& a){ a.commandFindInFiles(); }},
    {"Next Result","F4",[](Application& a){ a.nextResult(); }},
    {"Previous Result","Shift+F4",[](Application& a){ a.previousResult(); }},
    {"Expand Selection to Line","Ctrl+L",[](Application& a){ a.expandSelectionToLine(); }},
    {"Invert Selection","",[](Application& a){ a.invertSelection(); }},
    {"Expand Selection to Tag","Ctrl+Shift+A",[](Application& a){ a.expandSelectionToTag(); }},
    {"Expand Selection to Brackets","Ctrl+Shift+M",[](Application& a){ a.expandSelectionToBrackets(); }},
    {"Expand Selection to Indentation","",[](Application& a){ a.expandSelectionToIndentation(); }},
    {"Expand Selection to Scope","Ctrl+Shift+Space",[](Application& a){ a.expandSelectionToScope(); }},
    {"Split Selection into Lines","Ctrl+Shift+L",[](Application& a){ a.splitSelectionIntoLines(); }},
    {"Single Selection","Escape",[](Application& a){ a.singleSelection(); }},
    {"Add Previous Line","Ctrl+Alt+Up",[](Application& a){ a.addPreviousLine(); }},
    {"Add Next Line","Ctrl+Alt+Down",[](Application& a){ a.addNextLine(); }},
    {"Undo Selection","Ctrl+U",[](Application& a){ a.softUndo(); }},
    {"Redo Selection","Ctrl+Shift+U",[](Application& a){ a.softRedo(); }},
    {"Goto Symbol","Ctrl+R",[](Application& a){ a.commandGotoSymbol(); }},
    {"Goto Line","Ctrl+G",[](Application& a){ a.commandGotoLine(); }},
    {"Goto Word","Ctrl+;",[](Application& a){ a.commandGotoWord(); }},
    {"Goto Symbol in Project","Ctrl+Shift+R",[](Application& a){ a.commandGotoSymbolInProject(); }},
    {"Goto Definition","F12",[](Application& a){ a.gotoDefinition(); }},
    {"Goto Reference","Shift+F12",[](Application& a){ a.gotoReference(); }},
    {"Jump Back","Alt+-",[](Application& a){ a.jumpBack(); }},
    {"Jump Forward","Alt+Shift+-",[](Application& a){ a.jumpForward(); }},
    {"Jump to Matching Bracket","Ctrl+M",[](Application& a){ a.jumpToMatchingBracket(); }},
    {"Next Modification","Ctrl+.",[](Application& a){ a.nextModification(); }},
    {"Previous Modification","Ctrl+,",[](Application& a){ a.previousModification(); }},
    {"Revert Hunk","Ctrl+K Ctrl+Z",[](Application& a){ a.revertHunk(); }},
    {"Next File","Ctrl+PageDown",[](Application& a){ a.nextTab(); }},
    {"Previous File","Ctrl+PageUp",[](Application& a){ a.previousTab(); }},
    {"View: Toggle Tabs","",[](Application& a){ a.toggleTabs(); }},
    {"View: Toggle Status Bar","",[](Application& a){ a.toggleStatusBar(); }},
    {"View: Toggle Distraction Free Mode","Shift+F11",[](Application& a){ a.toggleDistractionFree(); }},
    {"Layout: Single","Alt+Shift+1",[](Application& a){ a.setLayoutColumns(1); }},
    {"Layout: Columns 2","Alt+Shift+2",[](Application& a){ a.setLayoutColumns(2); }},
    {"Layout: Columns 3","Alt+Shift+3",[](Application& a){ a.setLayoutColumns(3); }},
    {"Layout: Columns 4","Alt+Shift+4",[](Application& a){ a.setLayoutColumns(4); }},
    {"Group: New","Ctrl+K Ctrl+Up",[](Application& a){ a.newGroup(); }},
    {"Group: Close","Ctrl+K Ctrl+Down",[](Application& a){ a.closeGroup(); }},
    {"Group: Focus Next","Ctrl+K Ctrl+Right",[](Application& a){ a.focusNeighboringGroup(true); }},
    {"Group: Focus Previous","Ctrl+K Ctrl+Left",[](Application& a){ a.focusNeighboringGroup(false); }},
    {"Build","Ctrl+B",[](Application& a){ a.runBuild(); }},
    {"Build With...","Ctrl+Shift+B",[](Application& a){ a.openBuildPicker(); }},
    {"Cancel Build","Ctrl+Break",[](Application& a){ a.cancelBuild(); }},
    {"Snippet: Insert Snippet...","",[](Application& a){ a.openSnippetPicker(); }},
    {"Paste from History","Ctrl+K Ctrl+V",[](Application& a){ a.openPasteHistory(); }},
    {"Spell Check: Toggle","F6",[](Application& a){ a.toggleSpellCheck(); }},
    {"Spell Check: Next Misspelling","Ctrl+F6",[](Application& a){ a.nextMisspelling(); }},
    {"Spell Check: Previous Misspelling","Ctrl+Shift+F6",[](Application& a){ a.previousMisspelling(); }},
    {"Spell Check: Suggestions","",[](Application& a){ a.openSpellSuggestions(); }},
    {"Spell Check: Add Word to Dictionary","",[](Application& a){ a.addWordToDictionary(); }},
    {"Spell Check: Choose Dictionary","",[](Application& a){ a.openDictionaryPicker(); }},
    {"UI: Select Color Scheme","",[](Application& a){ a.openColorSchemePicker(); }},
    {"Preferences: Settings","",[](Application& a){ a.openSettingsSplit(); }},
    {"UI: Select Theme","",[](Application& a){ a.openUiThemePicker(); }},
    {"UI: Customize Color Scheme","",[](Application& a){ a.customizeColorScheme(); }},
    {"View: Increase Font Size","Ctrl+=",[](Application& a){ a.changeFontSize(1); }},
    {"View: Decrease Font Size","Ctrl+-",[](Application& a){ a.changeFontSize(-1); }},
    {"View: Reset Font Size","",[](Application& a){ a.resetFontSize(); }},
    {"View: Ruler None","",[](Application& a){ a.setRuler(0); }},
    {"View: Ruler 80","",[](Application& a){ a.setRuler(80); }},
    {"View: Ruler 100","",[](Application& a){ a.setRuler(100); }},
    {"View: Word Wrap Column Automatic","",[](Application& a){ a.setWrapColumn(0); }},
    {"View: Word Wrap Column 80","",[](Application& a){ a.setWrapColumn(80); }},
    {"Project: Open Project","",[](Application& a){ a.openProject(); }},
    {"Project: Switch Project","Alt+Shift+P",[](Application& a){ a.openRecentProjectPicker(); }},
    {"Project: Save Project As","",[](Application& a){ a.saveProjectAs(); }},
    {"Project: Close Project","",[](Application& a){ a.closeProject(); }},
    {"Project: Edit Project","",[](Application& a){ a.editProject(); }},
    {"File: New Window","Ctrl+Shift+N",[](Application& a){ a.newWindow(); }},
    {"File: Close All Files","",[](Application& a){ a.closeAllFiles(); }},
    {"File: Close Window","Ctrl+Shift+W",[](Application& a){ a.closeWindow(); }},
    {"File: Reopen with Encoding","",[](Application& a){ a.openReopenEncodingPicker(); }},
    {"File: Save with Encoding","",[](Application& a){ a.openSaveEncodingPicker(); }},
    {"File: Line Endings Windows","",[](Application& a){ a.convertLineEndings(true); }},
    {"File: Line Endings Unix","",[](Application& a){ a.convertLineEndings(false); }},
    {"File: Print","",[](Application& a){ a.printDocument(); }},
    {"Copy as HTML","",[](Application& a){ a.copyAsHtml(); }},
    {"Macro: Record/Stop","Ctrl+Q",[](Application& a){ a.toggleMacroRecording(); }},
    {"Macro: Playback","Ctrl+Shift+Q",[](Application& a){ a.playMacro(); }},
    {"Macro: Save","",[](Application& a){ a.saveMacro(); }},
    {"Developer: New Plugin","",[](Application& a){ a.newPlugin(); }},
    {"Developer: New Snippet","",[](Application& a){ a.newSnippet(); }},
    {"Developer: New Syntax","",[](Application& a){ a.newSyntax(); }},
    {"Developer: New Build System","",[](Application& a){ a.newBuildSystem(); }},
    {"Developer: View Package File","",[](Application& a){ a.openPackageFilePicker(); }},
    {"Preferences: Mouse Bindings","",[](Application& a){ a.openMouseBindings(); }},
    {"Preferences: Browse Packages","",[](Application& a){ a.browsePackages(); }},
    {"Preferences: File Associations","",[](Application& a){ a.showFileAssociations(); }},
    {"Help: Documentation","",[](Application& a){ a.openDocumentation(); }},
    {"Help: Report a Bug","",[](Application& a){ a.reportBug(); }},
    {"Help: About Moreno Text","",[](Application& a){ a.showAbout(); }},
};

static constexpr int kBuiltinPaletteCount = 38;
static int paletteBuiltinTotal() { return kBuiltinPaletteCount + (int)(sizeof(extraPaletteCommands) / sizeof(extraPaletteCommands[0])); }
static const char* paletteLabelFor(int index) { return index < kBuiltinPaletteCount ? paletteCommands[index].label : extraPaletteCommands[index - kBuiltinPaletteCount].label; }
static const char* paletteShortcutFor(int index) { return index < kBuiltinPaletteCount ? paletteCommands[index].shortcut : extraPaletteCommands[index - kBuiltinPaletteCount].shortcut; }

static std::string lowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static float tabContextMenuWidth(FontAtlas& font) {
    float maxTextW = 0.f;
    for (const char* item : kTabContextItems) {
        if (!item || !item[0]) continue;
        maxTextW = std::max(maxTextW, font.measureText(item));
    }
    return std::clamp(maxTextW + 72.f, 300.f, 520.f);
}

void Application::updateCommandPalette() {
    commandPalette_.results.clear();
    std::string q = lowerCopy(commandPalette_.query);
    int count = paletteBuiltinTotal();
    for (int i = 0; i < count; ++i) {
        std::string label = lowerCopy(paletteLabelFor(i));
        if (q.empty() || label.find(q) != std::string::npos) commandPalette_.results.push_back(i);
    }
    for (int i = 0; i < (int)pluginCommands_.size(); ++i) {
        std::string label = lowerCopy(pluginCommands_[i].caption);
        std::string name = lowerCopy(pluginCommands_[i].name);
        if (q.empty() || label.find(q) != std::string::npos || name.find(q) != std::string::npos) commandPalette_.results.push_back(count + i);
    }
    if (commandPalette_.selected >= (int)commandPalette_.results.size()) commandPalette_.selected = (int)commandPalette_.results.size() - 1;
    if (commandPalette_.selected < 0) commandPalette_.selected = commandPalette_.results.empty() ? -1 : 0;
    int maxScroll = std::max(0, (int)commandPalette_.results.size() - 12);
    if (commandPalette_.scroll > maxScroll) commandPalette_.scroll = maxScroll;
    if (commandPalette_.selected >= 0 && commandPalette_.selected < commandPalette_.scroll) commandPalette_.scroll = commandPalette_.selected;
    if (commandPalette_.selected >= commandPalette_.scroll + 12) commandPalette_.scroll = commandPalette_.selected - 11;
    if (commandPalette_.scroll < 0) commandPalette_.scroll = 0;
}

// Starts the plugin host and scans for plugin commands off the main thread so the window can paint first.
void Application::startPluginsAsync() {
    PluginHostPaths pluginPaths{paths_.exeDir, paths_.dataDir, paths_.packagesDir, paths_.installedPackagesDir, paths_.cacheDir, paths_.libDir};
    std::string packagesDir = paths_.packagesDir;
    pluginStartFuture_ = std::async(std::launch::async, [pluginPaths, packagesDir] {
        PluginStartResult result;
        auto scripts = PluginHost::discoverScripts(packagesDir);
        result.anyScripts = !scripts.empty();
        for (auto& command : PluginHost::discoverCommands(scripts, packagesDir)) result.commands.push_back({command.caption, command.name});
        PluginHost::start(pluginPaths);
        return result;
    });
}

void Application::pollPluginStart() {
    if (!pluginStartFuture_.valid()) return;
    if (pluginStartFuture_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
    PluginStartResult result = pluginStartFuture_.get();
    pluginCommands_ = std::move(result.commands);
    pluginEventsChecked_ = true;
    pluginEventsEnabled_ = result.anyScripts;
    firePluginWindowEvent("on_new_window");
    startupTick("plugin host started");
}

void Application::refreshPluginCommands() {
    pluginCommands_.clear();
    auto commands = PluginHost::discoverCommands(PluginHost::discoverScripts(paths_.packagesDir), paths_.packagesDir);
    pluginCommands_.reserve(commands.size());
    for (auto& command : commands) pluginCommands_.push_back({command.caption, command.name});
}

void Application::executePluginCommand(int index) {
    if (index < 0 || index >= (int)pluginCommands_.size()) return;
    const std::string& commandName = pluginCommands_[index].name;
    uint32_t now = SDL_GetTicks();
    if (!pendingPluginCommand_.empty() && pendingPluginCommand_ == commandName && now - pendingPluginCommandTicks_ < 5000) {
        consoleBuffer_ += "[plugin-command] ignored duplicate " + commandName + "\n";
        return;
    }
    pendingPluginCommand_ = commandName;
    pendingPluginCommandTicks_ = now;
    PluginHostPaths pluginPaths{paths_.exeDir, paths_.dataDir, paths_.packagesDir, paths_.installedPackagesDir, paths_.cacheDir, paths_.libDir};
    PluginHost::runCommand(pluginPaths, commandName);
}

void Application::executePaletteCommand(int commandIndex) {
    int builtinCount = paletteBuiltinTotal();
    if (commandIndex >= builtinCount) { executePluginCommand(commandIndex - builtinCount); return; }
    if (commandIndex >= kBuiltinPaletteCount) { extraPaletteCommands[commandIndex - kBuiltinPaletteCount].run(*this); return; }
    switch (commandIndex) {
        case 0: newBuffer(); break;
        case 1: openFileDialog(); break;
        case 2: openFolderDialog(); break;
        case 3: saveFile(); break;
        case 4: saveFileAs(); break;
        case 5: saveAll(); break;
        case 6: closeCurrentTab(); break;
        case 7: reopenClosedTab(); break;
        case 8: revertFile(); break;
        case 9: doUndo(); break;
        case 10: doRedo(); break;
        case 11: cutSelectionOrLine(); break;
        case 12: copySelectionOrLine(); break;
        case 13: pasteClipboard(false); break;
        case 14: pasteClipboard(true); break;
        case 15: commandSelectAll(); break;
        case 16: commandFind(); break;
        case 17: commandReplace(); break;
        case 18: commandGotoAnything(); break;
        case 19: toggleSidebar(); break;
        case 20: toggleMinimap(); break;
        case 21: toggleFullscreen(); break;
        case 22: wordWrap_ = !wordWrap_; break;
        case 23: swapLineUp(); break;
        case 24: swapLineDown(); break;
        case 25: duplicateLine(); break;
        case 26: deleteLine(); break;
        case 27: joinLines(); break;
        case 28: toggleLineComment(); break;
        case 29: toggleBlockComment(); break;
        case 30: convertCaseUpper(); break;
        case 31: convertCaseLower(); break;
        case 32: convertCaseTitle(); break;
        case 33: convertCaseSwap(); break;
        case 34: toggleBookmark(); break;
        case 35: nextBookmark(); break;
        case 36: prevBookmark(); break;
        case 37: clearBookmarks(); break;
    }
}

void Application::updateGotoResults() {
    if (promptActive_) { goto_.items.clear(); goto_.subtexts.clear(); goto_.scores.clear(); goto_.data.clear(); return; }
    goto_.items.clear(); goto_.subtexts.clear(); goto_.scores.clear(); goto_.data.clear();
    const std::string& q = goto_.query;
    if (q.empty()) return;
    if (q.rfind("@@", 0) == 0) {
        gotoMode_ = ProjectSymbols;
        updateProjectSymbolResults(q.substr(2));
    } else if (q[0] == '?') {
        gotoMode_ = SpellSuggest;
        updateSpellSuggestionResults();
    } else if (q[0] == '+') {
        gotoMode_ = Dictionaries;
        updateDictionaryResults(q.substr(1));
    } else if (q[0] == '~') {
        gotoMode_ = PackageFiles;
        updatePackageFileResults(q.substr(1));
    } else if (q[0] == '*') {
        gotoMode_ = Encodings;
        updateEncodingResults(q.substr(1));
    } else if (q[0] == '^') {
        gotoMode_ = Projects;
        updateProjectResults(q.substr(1));
    } else if (q[0] == '%') {
        gotoMode_ = PasteHistory;
        updatePasteHistoryResults(q.substr(1));
    } else if (q[0] == '$') {
        gotoMode_ = Snippets;
        updateSnippetResults(q.substr(1));
    } else if (q[0] == '=') {
        gotoMode_ = ColorSchemes;
        updateColorSchemeResults(q.substr(1));
    } else if (q[0] == '&') {
        gotoMode_ = UiThemes;
        updateUiThemeResults(q.substr(1));
    } else if (q[0] == '!') {
        gotoMode_ = Builds;
        updateBuildPickerResults(q.substr(1));
    } else if (q[0] == '@') {
        gotoMode_ = Symbols;
        std::string pat = q.substr(1);
        std::regex re(R"((?:function|def|class|struct|void|int|string|var|let|const|async)\s+(\w+))", std::regex::icase);
        for (auto it = std::sregex_iterator(textBuffer.begin(), textBuffer.end(), re); it != std::sregex_iterator(); ++it) {
            std::string name = (*it)[1].str();
            size_t pos = (size_t)it->position() + (*it)[0].str().find(name);
            size_t ln = lineOfPos(pos) + 1;
            if (pat.empty() || name.find(pat) != std::string::npos) {
                goto_.items.push_back(name);
                goto_.subtexts.push_back("line " + std::to_string(ln));
            }
        }
    } else if (q[0] == ':') {
        gotoMode_ = Lines;
        int ln = 0; for (char c : q.substr(1)) if (isdigit(c)) ln = ln * 10 + (c - '0');
        if (ln > 0 && ln <= (int)totalLines()) {
            size_t p = lineStartForLine(ln - 1);
            selections_[0].anchor = selections_[0].cursor = p;
            ensureCursorVisible();
        }
    } else if (q[0] == '#') {
        gotoMode_ = Words;
        std::string pat = q.substr(1);
        if (pat.empty()) return;
        std::unordered_set<std::string> seen;
        std::string word;
        for (size_t i = 0; i < textBuffer.size(); ++i) {
            char c = textBuffer[i];
            if (isalnum(c) || c == '_') word += c;
            else { if (word.size() >= 2 && word.find(pat) != std::string::npos && seen.insert(word).second) goto_.items.push_back(word); word.clear(); }
        }
        if (word.size() >= 2 && word.find(pat) != std::string::npos && seen.insert(word).second) goto_.items.push_back(word);
    } else {
        gotoMode_ = Files;
        updateFileResults(q);
    }
    goto_.selected = goto_.items.empty() ? -1 : 0;
}

void Application::updateAutocomplete() {
    acItems_.clear(); acInsert_.clear(); acActive_ = false;
    if (!autoCompleteOn_) return;
    // Right after a '.', plugins (language servers) are asked for members even before a prefix is typed.
    acMember_ = acPrefixStart_ > 0 && acPrefixStart_ <= textBuffer.size() && textBuffer[acPrefixStart_ - 1] == '.';
    if (acPrefix_.size() < 2) { if (acMember_) requestPluginCompletions(); return; }
    std::unordered_map<std::string, size_t> nearest;   // word -> distance of its closest occurrence to the caret
    size_t caret = std::min(selections_[0].cursor, textBuffer.size());
    size_t from = caret > 400000 ? caret - 400000 : 0, to = std::min(textBuffer.size(), caret + 400000);   // keeps typing quick in huge files
    std::string word;
    size_t wordStart = from;
    auto consider = [&]() {
        if (word.size() >= acPrefix_.size() && word != acPrefix_) {
            bool match = true;
            for (size_t j = 0; j < acPrefix_.size() && match; ++j)
                if (tolower(static_cast<unsigned char>(word[j])) != tolower(static_cast<unsigned char>(acPrefix_[j]))) match = false;
            if (match && !(wordStart <= caret && caret <= wordStart + word.size())) {   // not the word being typed
                size_t dist = wordStart > caret ? wordStart - caret : caret - wordStart;
                auto it = nearest.find(word);
                if (it == nearest.end()) nearest.emplace(word, dist); else it->second = std::min(it->second, dist);
            }
        }
    };
    for (size_t i = from; i < to; ++i) {
        char c = textBuffer[i];
        if (isalnum(static_cast<unsigned char>(c)) || c == '_') { if (word.empty()) wordStart = i; word += c; }
        else { consider(); word.clear(); }
    }
    consider();
    std::vector<std::pair<std::string, size_t>> ranked(nearest.begin(), nearest.end());
    auto caseHit = [&](const std::string& w) { return w.compare(0, acPrefix_.size(), acPrefix_) == 0; };
    std::sort(ranked.begin(), ranked.end(), [&](const auto& a, const auto& b) {
        bool ca = caseHit(a.first), cb = caseHit(b.first);
        if (ca != cb) return ca;                                   // a match in the typed case wins
        if (a.second != b.second) return a.second < b.second;      // then the one nearest the caret
        return a.first < b.first;
    });
    for (auto& r : ranked) { acItems_.push_back(r.first); if (acItems_.size() >= 10) break; }
    if (!acItems_.empty()) { acActive_ = true; acSelected_ = 0; }
    acInsert_.assign(acItems_.size(), std::string());
    requestPluginCompletions();
}

void Application::acceptAutocomplete() {
    if (!acActive_ || acSelected_ >= (int)acItems_.size()) return;
    if (acSelected_ < (int)acInsert_.size() && !acInsert_[acSelected_].empty()) {
        std::string insert = acInsert_[acSelected_];
        size_t cursor = std::min(selections_[0].cursor, textBuffer.size());
        size_t from = cursor >= acPrefix_.size() ? cursor - acPrefix_.size() : 0;
        pushUndo();
        textBuffer.erase(from, cursor - from);
        selections_.clear(); selections_.emplace_back(from);
        invalidateLineIndex();
        acActive_ = false;
        if (insert.find('$') != std::string::npos) insertSnippet(insert);
        else {
            textBuffer.insert(from, insert);
            selections_.clear(); selections_.emplace_back(from + insert.size());
            invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true;
        }
        return;
    }
    std::string completion = acItems_[acSelected_].substr(acPrefix_.size());
    size_t pos = selections_[0].cursor;
    textBuffer.insert(pos, completion);
    selections_[0].anchor = selections_[0].cursor = pos + completion.size();
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true;
    acActive_ = false;
}

// ── line operations ──

namespace {

size_t lineStartOf(const std::string& t, size_t p) {
    p = std::min(p, t.size());
    while (p > 0 && t[p - 1] != '\n') --p;
    return p;
}

size_t lineEndOf(const std::string& t, size_t p) {
    p = std::min(p, t.size());
    while (p < t.size() && t[p] != '\n') ++p;
    return p;
}

// The whole lines a selection touches, as a [begin, end) byte range that includes the last line's newline.
// A selection that stops exactly at the start of a line does not take that line.
std::pair<size_t, size_t> wholeLines(const std::string& t, const SelRange& s) {
    size_t a = s.min(), b = s.max();
    if (b > a && b > 0 && t[b - 1] == '\n') --b;
    size_t end = lineEndOf(t, b);
    if (end < t.size()) ++end;
    return {lineStartOf(t, a), end};
}

// Moves the lines the first selection covers up or down by swapping them with the neighbouring line.
void swapLines(std::string& t, SelRange& s, bool up) {
    size_t a = s.min(), b = s.max();
    if (b > a && b > 0 && t[b - 1] == '\n') --b;
    size_t blockStart = lineStartOf(t, a), blockEnd = lineEndOf(t, b);   // blockEnd leaves out the newline
    long d = 0;
    if (up) {
        if (blockStart == 0) return;
        size_t prevStart = lineStartOf(t, blockStart - 1), prevEnd = blockStart - 1;
        std::string prev = t.substr(prevStart, prevEnd - prevStart), block = t.substr(blockStart, blockEnd - blockStart);
        t.replace(prevStart, blockEnd - prevStart, block + "\n" + prev);
        d = -static_cast<long>(prev.size() + 1);
    } else {
        if (blockEnd >= t.size()) return;
        size_t nextStart = blockEnd + 1, nextEnd = lineEndOf(t, nextStart);
        std::string next = t.substr(nextStart, nextEnd - nextStart), block = t.substr(blockStart, blockEnd - blockStart);
        t.replace(blockStart, nextEnd - blockStart, next + "\n" + block);
        d = static_cast<long>(next.size() + 1);
    }
    s.anchor = static_cast<size_t>(static_cast<long>(s.anchor) + d);
    s.cursor = static_cast<size_t>(static_cast<long>(s.cursor) + d);
}

}  // namespace

void Application::swapLineUp() {
    if (binaryView_ || selections_.empty()) return;
    pushUndo();
    swapLines(textBuffer, selections_[0], true);
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; ensureCursorVisible();
}

void Application::swapLineDown() {
    if (binaryView_ || selections_.empty()) return;
    pushUndo();
    swapLines(textBuffer, selections_[0], false);
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; ensureCursorVisible();
}

// With a selection, copies the selected text right after it and selects the copy; with none, duplicates the line below. Works for every caret.
void Application::duplicateLine() {
    if (binaryView_ || selections_.empty()) return;
    pushUndo();
    std::vector<SelRange> sels = selections_;
    std::sort(sels.begin(), sels.end(), [](const SelRange& a, const SelRange& b) { return a.min() < b.min(); });
    struct Op { size_t at; std::string text; bool selected; size_t caretOffset; };
    std::vector<Op> ops;
    for (auto& s : sels) {
        if (s.hasSelection()) {
            std::string txt = textBuffer.substr(s.min(), s.max() - s.min());
            ops.push_back({s.max(), txt, true, 0});
        } else {
            size_t ls = lineStartOf(textBuffer, s.cursor), le = lineEndOf(textBuffer, s.cursor);
            ops.push_back({le, "\n" + textBuffer.substr(ls, le - ls), false, 1 + (s.cursor - ls)});
        }
    }
    std::vector<SelRange> out;
    size_t shiftAcc = 0;
    for (auto& op : ops) {
        size_t at = op.at + shiftAcc;
        if (op.selected) out.emplace_back(at, at + op.text.size());
        else out.emplace_back(at + op.caretOffset);
        shiftAcc += op.text.size();
    }
    for (size_t i = ops.size(); i-- > 0;) textBuffer.insert(ops[i].at, ops[i].text);
    selections_ = out;
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; ensureCursorVisible();
}

// Removes every line any caret or selection touches.
void Application::deleteLine() {
    if (binaryView_ || selections_.empty()) return;
    pushUndo();
    std::vector<std::pair<size_t, size_t>> ranges;
    for (auto& s : selections_) ranges.push_back(wholeLines(textBuffer, s));
    std::sort(ranges.begin(), ranges.end());
    std::vector<std::pair<size_t, size_t>> merged;
    for (auto& r : ranges) {
        if (!merged.empty() && r.first <= merged.back().second) merged.back().second = std::max(merged.back().second, r.second);
        else merged.push_back(r);
    }
    for (auto& r : merged) if (r.second >= textBuffer.size() && r.first > 0 && textBuffer.back() != '\n') --r.first;   // the last line takes the newline before it
    std::vector<SelRange> out;
    size_t removed = 0;
    for (auto& r : merged) { out.emplace_back(r.first - removed); removed += r.second - r.first; }
    for (size_t i = merged.size(); i-- > 0;) textBuffer.erase(merged[i].first, merged[i].second - merged[i].first);
    for (auto& s : out) s.anchor = s.cursor = std::min(s.cursor, textBuffer.size());
    selections_ = out;
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; ensureCursorVisible();
}

// Joins each caret's line with the next one, or all the lines a selection spans, separated by a single space.
void Application::joinLines() {
    if (binaryView_ || selections_.empty()) return;
    std::vector<SelRange> sels = selections_;
    std::sort(sels.begin(), sels.end(), [](const SelRange& a, const SelRange& b) { return a.min() < b.min(); });
    struct Job { size_t first, last; };   // the stretch from the end of the first line to the end of the last line
    std::vector<Job> jobs;
    for (auto& s : sels) {
        size_t first = lineEndOf(textBuffer, s.min()), last = lineEndOf(textBuffer, s.max());
        if (first >= textBuffer.size()) continue;
        if (last == first) last = lineEndOf(textBuffer, first + 1);
        if (!jobs.empty() && first <= jobs.back().last) { jobs.back().last = std::max(jobs.back().last, last); continue; }
        jobs.push_back({first, last});
    }
    if (jobs.empty()) return;
    pushUndo();
    std::vector<std::string> joinedText;
    std::vector<size_t> joinPoint;
    for (auto& j : jobs) {
        std::string region = textBuffer.substr(j.first, j.last - j.first), joined;
        size_t i = 0, at = 0; bool seen = false;
        while (i < region.size()) {
            if (region[i] != '\n') { joined += region[i++]; continue; }
            size_t k = i + 1;
            while (k < region.size() && (region[k] == ' ' || region[k] == '\t' || region[k] == '\r')) ++k;
            while (!joined.empty() && (joined.back() == ' ' || joined.back() == '\t' || joined.back() == '\r')) joined.pop_back();
            if (!seen) { at = joined.size(); seen = true; }
            if (k < region.size() && region[k] != '\n') joined += ' ';
            i = k;
        }
        joinedText.push_back(joined); joinPoint.push_back(at);
    }
    std::vector<SelRange> out;
    long shiftAcc = 0;
    for (size_t n = 0; n < jobs.size(); ++n) {
        out.emplace_back(static_cast<size_t>(static_cast<long>(jobs[n].first + joinPoint[n]) + shiftAcc));
        shiftAcc += static_cast<long>(joinedText[n].size()) - static_cast<long>(jobs[n].last - jobs[n].first);
    }
    for (size_t n = jobs.size(); n-- > 0;) textBuffer.replace(jobs[n].first, jobs[n].last - jobs[n].first, joinedText[n]);
    selections_ = out;
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; ensureCursorVisible();
}

// ── comment toggle ──

std::string Application::commentToken() const {
    std::string lang = syntax_->languageName();
    if (lang=="Python"||lang=="ShellScript"||lang=="Ruby"||lang=="R"||lang=="TOML"||lang=="YAML") return "#";
    if (lang=="SQL"||lang=="Lua") return "--";
    return "//";
}

void Application::toggleLineComment() {
    pushUndo();
    std::string token = commentToken();
    bool isHTML = (token == "<!--");
    auto& sel = selections_[0];
    size_t a = sel.hasSelection() ? lineStart(sel.min()) : lineStart(sel.cursor);
    size_t b = sel.hasSelection() ? lineEnd(sel.max()) : lineEnd(sel.cursor);
    size_t la = lineOfPos(a), lb = lineOfPos(b);
    bool allCommented = true;
    for (size_t ln = la; ln <= lb; ++ln) {
        size_t ls = lineStartForLine(ln), le = lineEnd(ls);
        size_t first = ls; while (first < le && (textBuffer[first]==' '||textBuffer[first]=='\t')) ++first;
        if (isHTML) { if (first+3 >= le || textBuffer.compare(first,4,"<!--")!=0) allCommented = false; }
        else { if (first+token.size() > le || textBuffer.compare(first,token.size(),token)!=0) allCommented = false; }
    }
    for (size_t ln = la; ln <= lb; ++ln) {
        size_t ls = lineStartForLine(ln), le = lineEnd(ls);
        size_t first = ls; while (first < le && (textBuffer[first]==' '||textBuffer[first]=='\t')) ++first;
        if (allCommented) {
            if (isHTML) { textBuffer.erase(first, 4); size_t ce = le - 4; while (ce > first && textBuffer.compare(ce,3,"-->")!=0) --ce; if (ce > first) textBuffer.erase(ce, 3); }
            else textBuffer.erase(first, token.size());
        } else {
            if (isHTML) textBuffer.insert(first, "<!-- ");
            else textBuffer.insert(first, token + " ");
        }
    }
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true;
}

void Application::toggleBlockComment() {
    auto& sel = selections_[0];
    if (!sel.hasSelection()) { sel.anchor = lineStart(sel.cursor); sel.cursor = lineEnd(sel.cursor); }
    pushUndo();
    size_t a = sel.min(), b = sel.max();
    std::string lang = syntax_->languageName();
    std::string open = (lang=="HTML"||lang=="XML") ? "<!--" : "/*";
    std::string close = (lang=="HTML"||lang=="XML") ? "-->" : "*/";
    textBuffer.insert(b, close);
    textBuffer.insert(a, open);
    sel.anchor = a; sel.cursor = b + open.size() + close.size();
    invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true;
}

// ── bookmarks ──

void Application::toggleBookmark() {
    int line = (int)lineOfPos(selections_[0].cursor);
    if (bookmarks_.count(line)) bookmarks_.erase(line); else bookmarks_.insert(line);
}
void Application::nextBookmark() {
    if (bookmarks_.empty()) return;
    int cur = (int)lineOfPos(selections_[0].cursor);
    auto it = bookmarks_.upper_bound(cur);
    if (it == bookmarks_.end()) it = bookmarks_.begin();
    selections_[0].anchor = selections_[0].cursor = lineStartForLine(*it);
    ensureCursorVisible();
}
void Application::prevBookmark() {
    if (bookmarks_.empty()) return;
    int cur = (int)lineOfPos(selections_[0].cursor);
    auto it = bookmarks_.lower_bound(cur);
    if (it == bookmarks_.begin()) it = bookmarks_.end();
    --it;
    selections_[0].anchor = selections_[0].cursor = lineStartForLine(*it);
    ensureCursorVisible();
}
void Application::clearBookmarks() { bookmarks_.clear(); }
void Application::selectAllBookmarks() {
    if (bookmarks_.empty()) return;
    std::vector<SelRange> next;
    for (int ln : bookmarks_) {
        if (ln < 0 || static_cast<size_t>(ln) >= totalLines()) continue;
        size_t s = lineStartForLine(ln), e = lineEnd(s);
        SelRange sel(s); sel.anchor = s; sel.cursor = e;
        next.push_back(sel);
    }
    if (next.empty()) return;
    selections_ = std::move(next);
    ensureCursorVisible();
}

// ── convert case ──

void Application::ensureWordSel() {
    auto& sel = selections_[0];
    if (!sel.hasSelection()) {
        size_t p = sel.cursor, ls = lineStart(p), le = lineEnd(p);
        size_t ws = p; while (ws > ls && (isalnum(textBuffer[ws-1])||textBuffer[ws-1]=='_')) --ws;
        size_t we = p; while (we < le && (isalnum(textBuffer[we])||textBuffer[we]=='_')) ++we;
        if (we > ws) { sel.anchor = ws; sel.cursor = we; }
    }
}

void Application::convertCaseUpper() {
    ensureWordSel(); if (!selections_[0].hasSelection()) return;
    pushUndo(); size_t a = selections_[0].min(), b = selections_[0].max();
    for (size_t i = a; i < b; ++i) textBuffer[i] = (char)toupper((unsigned char)textBuffer[i]);
    dirty_ = true;
}
void Application::convertCaseLower() {
    ensureWordSel(); if (!selections_[0].hasSelection()) return;
    pushUndo(); size_t a = selections_[0].min(), b = selections_[0].max();
    for (size_t i = a; i < b; ++i) textBuffer[i] = (char)tolower((unsigned char)textBuffer[i]);
    dirty_ = true;
}
void Application::convertCaseTitle() {
    ensureWordSel(); if (!selections_[0].hasSelection()) return;
    pushUndo(); size_t a = selections_[0].min(), b = selections_[0].max();
    bool ws = true;
    for (size_t i = a; i < b; ++i) {
        if (isalnum((unsigned char)textBuffer[i])) { textBuffer[i] = ws ? (char)toupper((unsigned char)textBuffer[i]) : (char)tolower((unsigned char)textBuffer[i]); ws = false; }
        else ws = true;
    }
    dirty_ = true;
}
void Application::convertCaseSwap() {
    ensureWordSel(); if (!selections_[0].hasSelection()) return;
    pushUndo(); size_t a = selections_[0].min(), b = selections_[0].max();
    for (size_t i = a; i < b; ++i) {
        char c = textBuffer[i];
        if (isupper((unsigned char)c)) textBuffer[i] = (char)tolower((unsigned char)c);
        else if (islower((unsigned char)c)) textBuffer[i] = (char)toupper((unsigned char)c);
    }
    dirty_ = true;
}

// ── auto pair ──

void Application::handleAutoPair(const char* text) {
    if (!autoPair_ || text[1] != 0 || selections_.size() > 1) { insertText(text); return; }
    char c = text[0];
    auto& sel = selections_[0];
    static const struct { char open, close; } pairs[] = {{'(',')'},{'[',']'},{'{','}'},{'"','"'},{'\'','\''}};
    char close = 0;
    for (auto& p : pairs) if (p.open == c) { close = p.close; break; }
    if (!close && (c == ')' || c == ']' || c == '}') && !sel.hasSelection() && sel.cursor < textBuffer.size() && textBuffer[sel.cursor] == c) {
        sel.anchor = sel.cursor = sel.cursor + 1;
        return;
    }
    if (!close && (c == ')' || c == ']' || c == '}') && autoIndent_ && !sel.hasSelection() && !binaryView_) {
        // A closing bracket typed on an indented, otherwise empty line steps that line back one indent level.
        size_t ls = lineStart(sel.cursor), le = lineEnd(sel.cursor), p = sel.cursor;
        bool blankBefore = p > ls, blankAfter = true;
        for (size_t i = ls; i < p; ++i) if (textBuffer[i] != ' ' && textBuffer[i] != '\t') { blankBefore = false; break; }
        for (size_t i = p; i < le; ++i) if (textBuffer[i] != ' ' && textBuffer[i] != '\t') { blankAfter = false; break; }
        if (blankBefore && blankAfter) {
            size_t cut = 0;
            if (textBuffer[p - 1] == '\t') cut = 1;
            else { size_t spaces = 0; while (spaces < p - ls && textBuffer[p - 1 - spaces] == ' ') ++spaces; cut = std::min<size_t>(spaces, (size_t)std::max(1, tabSize_)); }
            if (cut) {
                pushUndo();
                textBuffer.erase(p - cut, cut);
                invalidateLineIndex();
                sel.anchor = sel.cursor = p - cut;
                dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true;
            }
        }
        insertText(text); return;
    }
    if (!close) { insertText(text); return; }
    if (sel.hasSelection()) {
        pushUndo();
        size_t a = sel.min(), b = sel.max();
        std::string wrapped = std::string(1,c) + textBuffer.substr(a, b-a) + close;
        textBuffer.replace(a, b-a, wrapped);
        sel.anchor = a + 1; sel.cursor = a + 1 + (b - a);
        invalidateLineIndex(); dirty_ = true; syntaxDirty_ = true; indentsDirty_ = true;
        return;
    }
    if (sel.cursor < textBuffer.size() && textBuffer[sel.cursor] == close) {
        sel.anchor = sel.cursor = sel.cursor + 1;
        return;
    }
    auto wordByte = [](char ch) { return std::isalnum(static_cast<unsigned char>(ch)) || ch == '_' || static_cast<unsigned char>(ch) >= 0x80; };
    bool wordAfter = sel.cursor < textBuffer.size() && wordByte(textBuffer[sel.cursor]);
    bool wordBefore = sel.cursor > 0 && wordByte(textBuffer[sel.cursor - 1]);
    if (wordAfter || (c == close && wordBefore) || (c == '\'' && wordBefore) || (c == '"' && sel.cursor > 0 && textBuffer[sel.cursor - 1] == c)) { insertText(text); return; }   // don't, 5", "" + "
    std::string ins; ins += c; ins += close;
    insertText(ins);
    selections_[0].anchor = selections_[0].cursor = selections_[0].cursor - 1;
}

void Application::closeAllPopups() {
    titlebar_->closeMenuPopup();
    tabDropdownOpen_ = false; tabContextOpen_ = false;
    sidebarContextOpen_ = false;
    if (pluginQuickPanel_.active) finishPluginQuickPanel(-1);
    statusPopup_ = StatusPopup::None;
    acActive_ = false; commandPalette_.active = false;
    hidePopupWindow();
}

void Application::openSettingsFile() {
    std::string settingsPath = SettingsManager::instance().path();
    if (!settingsPath.empty() && fs::exists(settingsPath)) openFile(settingsPath);
}

// Settings: the documented defaults on the left (regenerated every time, edits are discarded), the user's file on the right.
void Application::openSettingsSplit() {
    std::string user = SettingsManager::instance().path();
    if (user.empty() || !fs::exists(user)) return;
    fs::path defaults = fs::path(paths_.cacheDir) / "Preferences (Default).sublime-settings";
    std::error_code ec;
    fs::create_directories(defaults.parent_path(), ec);
    {
        std::ofstream out(defaults, std::ios::binary);
        out << "// Moreno Text default settings. Edits here are discarded.\n"
               "// Copy a setting into your user settings (right) to change it.\n{\n"
               "\t\"font_face\": \"Consolas\",\n\t\"font_size\": 12,\n\t\"font_bold\": false,\n\t\"sidebar_font_size\": 11,\n\t\"tab_font_size\": 12,\n"
               "\t\"tab_size\": 2,\n\t\"translate_tabs_to_spaces\": true,\n\t\"auto_indent\": true,\n\t\"word_wrap\": false,\n\t\"wrap_width\": 0,\n"
               "\t\"line_numbers\": true,\n\t\"highlight_line\": true,\n\t\"match_brackets\": true,\n\t\"match_tags\": true,\n\t\"match_selection\": true,\n"
               "\t\"auto_match_enabled\": true,\n\t\"scroll_past_end\": true,\n\t\"draw_white_space\": \"selection\",\n"
               "\t\"minimap_visible\": true,\n\t\"sidebar_visible\": false,\n"
               "\t\"hot_exit\": true,\n\t\"remember_open_files\": true,\n\t\"save_on_focus_lost\": false,\n"
               "\t\"trim_trailing_white_space_on_save\": false,\n\t\"ensure_newline_at_eof_on_save\": false,\n"
               "\t\"default_encoding\": \"UTF-8\",\n\t\"fallback_encoding\": \"Western (Windows 1252)\",\n\t\"default_line_ending\": \"system\",\n"
               "\t\"spell_check\": false,\n\t\"dictionary\": \"\",\n"
               "\t\"color_scheme\": \"\",\n\t\"theme\": \"Default.sublime-theme\"\n}\n";
    }
    setLayoutColumns(2);
    focusGroup(0);
    openFile(defaults.string());
    focusGroup(1);
    openFile(user);
}

void Application::openKeyBindingsFile() {
    fs::path path = fs::path(paths_.dataDir) / "Packages" / "User" / "Default (Windows).moreno-keymap";
    if (!fs::exists(path)) { fs::create_directories(path.parent_path()); std::ofstream file(path); if (file) file << "[]\n"; }
    openFile(path.string());
}

void Application::importVimSettings(bool neovim) {
    std::vector<fs::path> candidates;
    const char* home = std::getenv("USERPROFILE"); if (!home) home = std::getenv("HOME");
    const char* appData = std::getenv("LOCALAPPDATA");
    if (home) {
        fs::path root(home);
        if (neovim) { candidates.push_back(root / ".config" / "nvim" / "init.vim"); candidates.push_back(root / ".config" / "nvim" / "init.lua"); }
        else { candidates.push_back(root / ".vimrc"); candidates.push_back(root / "_vimrc"); candidates.push_back(root / "vimfiles" / "vimrc"); }
    }
    if (neovim && appData) { fs::path root(appData); candidates.push_back(root / "nvim" / "init.vim"); candidates.push_back(root / "nvim" / "init.lua"); }
    fs::path source;
    for (const auto& candidate : candidates) if (fs::is_regular_file(candidate)) { source = candidate; break; }
    if (source.empty()) { pluginStatusText_ = neovim ? "No Neovim init.vim or init.lua found" : "No vimrc found"; pluginStatusUntil_ = SDL_GetTicks() + 4000; return; }
    std::ifstream in(source); std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto& settings = SettingsManager::instance();
    auto number = [&](const std::regex& pattern, const char* key) { std::smatch match; if (std::regex_search(text, match, pattern)) settings.set(key, std::stoi(match[1].str())); };
    number(std::regex(R"((?:tabstop|ts)\s*=\s*(\d+))", std::regex::icase), "tab_size");
    number(std::regex(R"(vim\.o\.(?:tabstop|shiftwidth)\s*=\s*(\d+))", std::regex::icase), "tab_size");
    auto enabled = [&](const std::string& on, const std::string& off, const char* key) { if (std::regex_search(text, std::regex(on, std::regex::icase))) settings.set(key, true); if (std::regex_search(text, std::regex(off, std::regex::icase))) settings.set(key, false); };
    enabled(R"((?:^|\s)(?:set\s+)?expandtab\b|vim\.o\.expandtab\s*=\s*true)", R"((?:^|\s)(?:set\s+)?noexpandtab\b|vim\.o\.expandtab\s*=\s*false)", "translate_tabs_to_spaces");
    enabled(R"((?:^|\s)(?:set\s+)?wrap\b|vim\.o\.wrap\s*=\s*true)", R"((?:^|\s)(?:set\s+)?nowrap\b|vim\.o\.wrap\s*=\s*false)", "word_wrap");
    enabled(R"((?:^|\s)(?:set\s+)?number\b|vim\.o\.number\s*=\s*true)", R"((?:^|\s)(?:set\s+)?nonumber\b|vim\.o\.number\s*=\s*false)", "line_numbers");
    enabled(R"((?:^|\s)(?:set\s+)?cursorline\b|vim\.o\.cursorline\s*=\s*true)", R"((?:^|\s)(?:set\s+)?nocursorline\b|vim\.o\.cursorline\s*=\s*false)", "highlight_line");
    settings.save();
    tabSize_ = std::clamp(settings.get<int>("tab_size", tabSize_), 1, 16);
    useTabs_ = !settings.get<bool>("translate_tabs_to_spaces", !useTabs_);
    wordWrap_ = settings.get<bool>("word_wrap", wordWrap_);
    pluginStatusText_ = "Imported " + source.filename().string() + " into Preferences.sublime-settings";
    pluginStatusUntil_ = SDL_GetTicks() + 5000;
}

void Application::buildVisualLineMap(float editorWidth, float gutterWidth) {
    visualLines_.clear();
    if (!wordWrap_) return;
    float wrapWidth = editorWidth - gutterWidth - 16.f;
    if (wrapColumn_ > 0) wrapWidth = std::min(wrapWidth, fontAtlas().measureText(std::string(static_cast<size_t>(wrapColumn_), '0')));
    if (wrapWidth < 50.f) wrapWidth = 50.f;
    float charW = std::max(1.f, fontAtlas().measureText(" "));
    int maxCols = std::max(10, (int)(wrapWidth / charW));
    size_t nLines = totalLines();
    for (size_t ln = 0; ln < nLines; ++ln) {
        if (isFolded(ln)) continue;
        size_t ls = lineStartForLine(ln), le = lineEnd(ls);
        int lineLen = (int)(le - ls);
        if (lineLen <= maxCols) {
            visualLines_.push_back({(int)ln, 0, lineLen});
            continue;
        }
        int col = 0;
        while (col < lineLen) {
            int remaining = lineLen - col;
            if (remaining <= maxCols) {
                visualLines_.push_back({(int)ln, col, lineLen});
                break;
            }
            // find wrap point at word boundary
            int breakCol = col + maxCols;
            int bestBreak = breakCol;
            for (int i = breakCol; i > col + maxCols / 2; --i) {
                char c = textBuffer[ls + i];
                if (c == ' ' || c == '\t') { bestBreak = i + 1; break; }
            }
            visualLines_.push_back({(int)ln, col, bestBreak});
            col = bestBreak;
        }
    }
}

// ── events ──

void Application::handleEvents() {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        if (e.type == SDL_QUIT) { running_ = false; return; }
        if (handleMiddleColumnSelect(e)) continue;
        if (pluginPopup_.active && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && handlePopupClick(static_cast<float>(e.button.x), static_cast<float>(e.button.y))) continue;
        if (pluginPopup_.active && (e.type == SDL_MOUSEBUTTONDOWN || (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE))) pluginPopup_.active = false;
        if (e.type == SDL_DROPFILE) {
            if (e.drop.file) {
                std::string dropped(e.drop.file);
                SDL_free(e.drop.file);
                try {
                    if (fs::is_directory(dropped)) loadFolder(dropped);
                    else openFile(dropped);
                } catch (...) {
                    openFile(dropped);
                }
            }
            continue;
        }
        if (e.type == SDL_USEREVENT && e.user.code == 0x4d41) { macroPlaying_ = false; continue; }
        if (e.type == SDL_USEREVENT && e.user.code == 0x4d43) { runQueuedMacroCommand(); continue; }
        if (e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) && e.key.keysym.sym == SDLK_q) {
            if (e.key.keysym.mod & KMOD_SHIFT) playMacro(); else toggleMacroRecording();
            continue;
        }
        if (e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_ALT) && e.key.keysym.sym == SDLK_F4) { running_ = false; return; }
        if (macroRecording_ && !macroPlaying_ && (e.type == SDL_KEYDOWN || e.type == SDL_TEXTINPUT)) macro_.push_back(e);
        if (popupWin_) {
            Uint32 popupId = SDL_GetWindowID(popupWin_);
            if (e.type == SDL_MOUSEMOTION && e.motion.windowID == popupId) {
                e.motion.x += static_cast<Sint32>(popupMainX_);
                e.motion.y += static_cast<Sint32>(popupMainY_);
            } else if ((e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) && e.button.windowID == popupId) {
                e.button.x += static_cast<Sint32>(popupMainX_);
                e.button.y += static_cast<Sint32>(popupMainY_);
            }
        }
        if (e.type == SDL_WINDOWEVENT && e.window.windowID == SDL_GetWindowID(window_) && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            if (inOsDialog_) continue;
            bool focusMovedToPopup = false;
            if (popupWin_ && (SDL_GetWindowFlags(popupWin_) & SDL_WINDOW_SHOWN)) {
                int gx = 0, gy = 0;
                SDL_GetGlobalMouseState(&gx, &gy);
                focusMovedToPopup = (SDL_GetWindowFlags(popupWin_) & SDL_WINDOW_INPUT_FOCUS) != 0
                    || (gx >= popupScreenX_ && gx < popupScreenX_ + (int)popupMainW_ && gy >= popupScreenY_ && gy < popupScreenY_ + (int)popupMainH_);
            }
            if (focusMovedToPopup) continue;
            if (SettingsManager::instance().get<bool>("save_on_focus_lost", false)) saveAll();
            titlebar_->closeMenuPopup();
            tabDropdownOpen_ = false; tabContextOpen_ = false; sidebarContextOpen_ = false; statusPopup_ = StatusPopup::None; acActive_ = false; commandPalette_.active = false;
            if (pluginQuickPanel_.active) finishPluginQuickPanel(-1);
            hidePopupWindow();
            continue;
        }
        if (popupWin_ && e.type == SDL_WINDOWEVENT && e.window.windowID == SDL_GetWindowID(popupWin_) && e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
            SDL_Window* focused = SDL_GetKeyboardFocus();
            if (focused != window_ && focused != popupWin_) {
                titlebar_->closeMenuPopup();
                tabDropdownOpen_ = false; tabContextOpen_ = false; sidebarContextOpen_ = false; statusPopup_ = StatusPopup::None; acActive_ = false; commandPalette_.active = false;
                if (pluginQuickPanel_.active) finishPluginQuickPanel(-1);
                hidePopupWindow();
            }
            continue;
        }
        if (handleDialogEvent(e)) continue;
        if (closeConfirmOpen_) {
            int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
            std::string name = closeConfirmIndex_ < tabs_.size() ? tabs_[closeConfirmIndex_].fileName : openFile_;
            CloseConfirmLayout dlg = makeCloseConfirmLayout(fontAtlas(), (float)ww, (float)wh, name);
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) { closeConfirmOpen_ = false; continue; }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                auto inButton = [&](float x, float w) { return mx >= x && mx <= x + w && my >= dlg.by && my <= dlg.by + dlg.bh; };
                if (inButton(dlg.saveX, dlg.saveW)) {
                    size_t idx = closeConfirmIndex_;
                    closeConfirmOpen_ = false;
                    switchToTab(idx);
                    saveFile();
                    if (!dirty_) closeTabNow(activeTab_);
                } else if (inButton(dlg.dontSaveX, dlg.dontSaveW)) {
                    size_t idx = closeConfirmIndex_;
                    closeConfirmOpen_ = false;
                    closeTabNow(idx);
                } else if (inButton(dlg.cancelX, dlg.cancelW) || (mx < dlg.mx || mx > dlg.mx + dlg.mw || my < dlg.my || my > dlg.my + dlg.mh)) closeConfirmOpen_ = false;
                continue;
            }
            continue;
        }
        if (e.type == SDL_KEYDOWN) {
            cursorLastInputTicks_ = SDL_GetTicks();
            auto mod = e.key.keysym.mod;
            if (e.key.keysym.sym == SDLK_f && (mod & KMOD_CTRL) && (mod & KMOD_SHIFT) && (mod & KMOD_ALT)) {
                debugFpsVisible_ = !debugFpsVisible_;
                continue;
            }
        }
        if (e.type == SDL_TEXTINPUT) {
            cursorLastInputTicks_ = SDL_GetTicks();
            if (hidePointerTyping_ && !pointerHidden_) { SDL_ShowCursor(SDL_DISABLE); pointerHidden_ = true; }
        }
        if (pointerHidden_ && (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN)) { SDL_ShowCursor(SDL_ENABLE); pointerHidden_ = false; }
        if (inputDrag_ && e.type == SDL_MOUSEMOTION) {   // dragging inside an input box extends its selection
            auto measure = [&](const std::string& s) { return fontAtlas().measureText(s); };
            float x = (float)e.motion.x - inputDragX_;
            switch (inputDrag_) {
            case 1: find_.qCur = LineEdit::offsetAtX(find_.query, x, measure); break;
            case 2: find_.rCur = LineEdit::offsetAtX(find_.replace, x, measure); break;
            case 3: commandPalette_.cursor = LineEdit::offsetAtX(commandPalette_.query, x, measure); break;
            case 4: goto_.cur = LineEdit::offsetAtX(goto_.query, x, measure); break;
            }
            continue;
        }
        if (inputDrag_ && e.type == SDL_MOUSEBUTTONUP) inputDrag_ = 0;
        // find mode input
        if (!find_.active) findEditorFocus_ = false;   // reopening the panel always starts in its field
        if (find_.active && !findEditorFocus_ && e.type == SDL_KEYDOWN) {
            auto mod = e.key.keysym.mod; auto sym = e.key.keysym.sym;
            if (sym == SDLK_ESCAPE) { find_.active = false; findPanelIsInFiles_ = false; acActive_ = false; continue; }
            if (sym == SDLK_TAB && find_.replaceActive) { findFocus_ = 1 - findFocus_; continue; }
            if (sym == SDLK_RETURN && findPanelIsInFiles_) { runFindInFiles(); continue; }
            if (sym == SDLK_RETURN) {
                if (findFocus_ == 1 && find_.replaceActive) {
                    doReplace();
                } else if (!find_.matches.empty()) {
                    if (mod & KMOD_SHIFT) find_.currentMatch = (find_.currentMatch + find_.matches.size() - 1) % find_.matches.size();
                    else find_.currentMatch = (find_.currentMatch + 1) % find_.matches.size();
                    selections_[0].anchor = selections_[0].cursor = find_.matches[find_.currentMatch];
                    ensureCursorVisible();
                }
                continue;
            }
            if ((mod & KMOD_CTRL) && (sym == SDLK_f || sym == SDLK_h || sym == SDLK_r)) continue;
            if ((mod & KMOD_CTRL) && !(mod & KMOD_ALT) && sym == SDLK_c &&
                (findFocus_ == 1 && find_.replaceActive ? find_.rCur == find_.rAnc : find_.qCur == find_.qAnc)) { commandCopy(); continue; }   // nothing selected in the box: copy from the editor
            if (!((mod & KMOD_ALT) && (sym == SDLK_r || sym == SDLK_c || sym == SDLK_w))) {
                bool inReplace = findFocus_ == 1 && find_.replaceActive;
                int r = inReplace ? LineEdit::key(find_.replace, find_.rCur, find_.rAnc, e.key) : LineEdit::key(find_.query, find_.qCur, find_.qAnc, e.key);
                if (r == 2 && !inReplace) findAllMatches();
                if (r) continue;
            }
            if ((mod & KMOD_ALT) && sym == SDLK_r) { find_.regex = !find_.regex; findAllMatches(); continue; }
            if ((mod & KMOD_ALT) && sym == SDLK_c) { find_.caseSensitive = !find_.caseSensitive; findAllMatches(); continue; }
            if ((mod & KMOD_ALT) && sym == SDLK_w) { find_.wholeWord = !find_.wholeWord; findAllMatches(); continue; }
            continue;
        }
        if (find_.active && !findEditorFocus_ && e.type == SDL_TEXTINPUT) {
            if (findFocus_ == 1 && find_.replaceActive) LineEdit::insert(find_.replace, find_.rCur, find_.rAnc, e.text.text);
            else { LineEdit::insert(find_.query, find_.qCur, find_.qAnc, e.text.text); findAllMatches(); }
            continue;
        }
        if (pluginInputPanel_.active && e.type == SDL_KEYDOWN) {
            auto sym = e.key.keysym.sym;
            if (sym == SDLK_ESCAPE) { finishPluginInputPanel(false); continue; }
            if (sym == SDLK_RETURN) { finishPluginInputPanel(true); continue; }
            LineEdit::key(pluginInputPanel_.text, pluginInputPanel_.cur, pluginInputPanel_.anc, e.key);
            continue;
        }
        if (pluginInputPanel_.active && e.type == SDL_TEXTINPUT) {
            LineEdit::insert(pluginInputPanel_.text, pluginInputPanel_.cur, pluginInputPanel_.anc, e.text.text);
            continue;
        }
        if (pluginQuickPanel_.active && e.type == SDL_KEYDOWN) {
            auto sym = e.key.keysym.sym;
            if (sym == SDLK_ESCAPE) { finishPluginQuickPanel(-1); continue; }
            int rows = pluginQuickPanel_.rich ? 4 : 12;
            int maxScroll = std::max(0, (int)pluginQuickPanel_.results.size() - rows);
            auto clampQuickPanelScroll = [&]() {
                if (pluginQuickPanel_.selected < pluginQuickPanel_.scroll) pluginQuickPanel_.scroll = pluginQuickPanel_.selected;
                if (pluginQuickPanel_.selected >= pluginQuickPanel_.scroll + rows) pluginQuickPanel_.scroll = pluginQuickPanel_.selected - rows + 1;
                if (pluginQuickPanel_.scroll < 0) pluginQuickPanel_.scroll = 0;
                if (pluginQuickPanel_.scroll > maxScroll) pluginQuickPanel_.scroll = maxScroll;
            };
            if (sym == SDLK_RETURN) { if (pluginQuickPanel_.selected >= 0 && pluginQuickPanel_.selected < (int)pluginQuickPanel_.results.size()) finishPluginQuickPanel(pluginQuickPanel_.results[pluginQuickPanel_.selected]); continue; }
            if (sym == SDLK_UP) { if (pluginQuickPanel_.selected > 0) --pluginQuickPanel_.selected; clampQuickPanelScroll(); continue; }
            if (sym == SDLK_DOWN) { if (pluginQuickPanel_.selected < (int)pluginQuickPanel_.results.size() - 1) ++pluginQuickPanel_.selected; clampQuickPanelScroll(); continue; }
            if (LineEdit::key(pluginQuickPanel_.query, pluginQuickPanel_.cur, pluginQuickPanel_.anc, e.key) == 2) updatePluginQuickPanelResults(pluginQuickPanel_);
            continue;
        }
        if (pluginQuickPanel_.active && e.type == SDL_TEXTINPUT) {
            LineEdit::insert(pluginQuickPanel_.query, pluginQuickPanel_.cur, pluginQuickPanel_.anc, e.text.text);
            updatePluginQuickPanelResults(pluginQuickPanel_);
            continue;
        }
        if (commandPalette_.active && e.type == SDL_KEYDOWN) {
            auto sym = e.key.keysym.sym;
            bool ctrl = (e.key.keysym.mod & KMOD_CTRL) != 0;
            bool shift = (e.key.keysym.mod & KMOD_SHIFT) != 0;
            auto& query = commandPalette_.query;
            auto hasQuerySelection = [&]() { return commandPalette_.cursor != commandPalette_.anchor; };
            auto eraseQuerySelection = [&]() {
                size_t first = std::min(commandPalette_.cursor, commandPalette_.anchor), last = std::max(commandPalette_.cursor, commandPalette_.anchor);
                query.erase(first, last - first); commandPalette_.cursor = commandPalette_.anchor = first;
            };
            auto previousChar = [&](size_t pos) { if (!pos) return pos; --pos; while (pos && (query[pos] & 0xC0) == 0x80) --pos; return pos; };
            auto nextChar = [&](size_t pos) { if (pos >= query.size()) return query.size(); ++pos; while (pos < query.size() && (query[pos] & 0xC0) == 0x80) ++pos; return pos; };
            auto wordLeft = [&](size_t pos) { while (pos && std::isspace((unsigned char)query[previousChar(pos)])) pos = previousChar(pos); while (pos && !std::isspace((unsigned char)query[previousChar(pos)])) pos = previousChar(pos); return pos; };
            auto wordRight = [&](size_t pos) { while (pos < query.size() && std::isspace((unsigned char)query[pos])) pos = nextChar(pos); while (pos < query.size() && !std::isspace((unsigned char)query[pos])) pos = nextChar(pos); return pos; };
            auto moveQueryCursor = [&](size_t pos) { commandPalette_.cursor = pos; if (!shift) commandPalette_.anchor = pos; };
            if (sym == SDLK_ESCAPE) { commandPalette_.active = false; continue; }
            auto scrollPaletteSelection = [&]() {
                if (commandPalette_.selected < commandPalette_.scroll) commandPalette_.scroll = commandPalette_.selected;
                if (commandPalette_.selected >= commandPalette_.scroll + 12) commandPalette_.scroll = commandPalette_.selected - 11;
                int maxScroll = std::max(0, (int)commandPalette_.results.size() - 12);
                if (commandPalette_.scroll < 0) commandPalette_.scroll = 0;
                if (commandPalette_.scroll > maxScroll) commandPalette_.scroll = maxScroll;
            };
            if (sym == SDLK_RETURN) {
                if (commandPalette_.selected >= 0 && commandPalette_.selected < (int)commandPalette_.results.size()) {
                    int idx = commandPalette_.results[commandPalette_.selected];
                    commandPalette_.active = false;
                    executePaletteCommand(idx);
                }
                continue;
            }
            if (sym == SDLK_UP) { if (commandPalette_.selected > 0) --commandPalette_.selected; scrollPaletteSelection(); continue; }
            if (sym == SDLK_DOWN) { if (commandPalette_.selected < (int)commandPalette_.results.size() - 1) ++commandPalette_.selected; scrollPaletteSelection(); continue; }
            if (ctrl && sym == SDLK_a) { commandPalette_.anchor = 0; commandPalette_.cursor = query.size(); continue; }
            if (sym == SDLK_HOME) { moveQueryCursor(0); continue; }
            if (sym == SDLK_END) { moveQueryCursor(query.size()); continue; }
            if (sym == SDLK_LEFT) { moveQueryCursor(ctrl ? wordLeft(commandPalette_.cursor) : previousChar(commandPalette_.cursor)); continue; }
            if (sym == SDLK_RIGHT) { moveQueryCursor(ctrl ? wordRight(commandPalette_.cursor) : nextChar(commandPalette_.cursor)); continue; }
            if (sym == SDLK_BACKSPACE) {
                if (hasQuerySelection()) eraseQuerySelection();
                else if (commandPalette_.cursor) { size_t start = ctrl ? wordLeft(commandPalette_.cursor) : previousChar(commandPalette_.cursor); query.erase(start, commandPalette_.cursor - start); commandPalette_.cursor = commandPalette_.anchor = start; }
                updateCommandPalette(); continue;
            }
            if (sym == SDLK_DELETE) {
                if (hasQuerySelection()) eraseQuerySelection();
                else if (commandPalette_.cursor < query.size()) { size_t end = ctrl ? wordRight(commandPalette_.cursor) : nextChar(commandPalette_.cursor); query.erase(commandPalette_.cursor, end - commandPalette_.cursor); }
                updateCommandPalette(); continue;
            }
            if (ctrl && (sym == SDLK_c || sym == SDLK_x || sym == SDLK_v)) {   // clipboard: same rules as the other input boxes
                if (LineEdit::key(query, commandPalette_.cursor, commandPalette_.anchor, e.key) == 2) updateCommandPalette();
                continue;
            }
            continue;
        }
        if (commandPalette_.active && e.type == SDL_TEXTINPUT) {
            size_t first = std::min(commandPalette_.cursor, commandPalette_.anchor), last = std::max(commandPalette_.cursor, commandPalette_.anchor);
            commandPalette_.query.replace(first, last - first, e.text.text);
            commandPalette_.cursor = commandPalette_.anchor = first + std::strlen(e.text.text);
            updateCommandPalette(); continue;
        }
        // goto mode
        if (!goto_.active) promptActive_ = false;
        if (goto_.active && e.type == SDL_KEYDOWN) {
            auto sym = e.key.keysym.sym;
            if (sym == SDLK_ESCAPE) { goto_.active = false; continue; }
            if (sym == SDLK_RETURN && promptActive_) {
                auto callback = promptCallback_;
                std::string text = goto_.query;
                promptActive_ = false; goto_.active = false;
                if (callback) callback(text);
                continue;
            }
            if (sym == SDLK_RETURN) {
                if (!goto_.items.empty() && goto_.selected >= 0 && goto_.selected < (int)goto_.items.size()) {
                    if (gotoMode_ == Lines) { goto_.active = false; ensureCursorVisible(); continue; }
                    if (gotoMode_ == ProjectSymbols && goto_.selected < (int)goto_.data.size()) {
                        const std::string entry = goto_.data[goto_.selected];
                        size_t bar = entry.rfind('|');
                        goto_.active = false;
                        if (bar != std::string::npos) openLocation(entry.substr(0, bar), static_cast<size_t>(std::strtoull(entry.c_str() + bar + 1, nullptr, 10)));
                        continue;
                    }
                    if (gotoMode_ == Files && goto_.selected < (int)goto_.data.size()) {
                        std::string target = goto_.data[goto_.selected];
                        goto_.active = false;
                        openGotoFile(target);
                        continue;
                    }
                    if (gotoMode_ == SpellSuggest && goto_.selected < (int)goto_.data.size()) {
                        std::string choice = goto_.data[goto_.selected];
                        goto_.active = false;
                        applySpellSuggestion(choice);
                        continue;
                    }
                    if (gotoMode_ == Dictionaries && goto_.selected < (int)goto_.data.size()) {
                        std::string dictionary = goto_.data[goto_.selected];
                        goto_.active = false;
                        chooseDictionary(dictionary);
                        continue;
                    }
                    if (gotoMode_ == PackageFiles && goto_.selected < (int)goto_.data.size()) {
                        std::string packageFile = goto_.data[goto_.selected];
                        goto_.active = false;
                        openFile(packageFile);
                        continue;
                    }
                    if (gotoMode_ == Encodings && goto_.selected < (int)goto_.data.size()) {
                        std::string choice = goto_.data[goto_.selected];
                        goto_.active = false;
                        applyEncodingChoice(choice);
                        continue;
                    }
                    if (gotoMode_ == Projects && goto_.selected < (int)goto_.data.size()) {
                        std::string project = goto_.data[goto_.selected];
                        goto_.active = false;
                        openProjectFile(project);
                        continue;
                    }
                    if (gotoMode_ == PasteHistory && goto_.selected < (int)goto_.data.size()) {
                        size_t historyIndex = static_cast<size_t>(std::strtoull(goto_.data[goto_.selected].c_str(), nullptr, 10));
                        goto_.active = false;
                        if (historyIndex < clipHistory_.size()) insertText(clipHistory_[historyIndex]);
                        continue;
                    }
                    if (gotoMode_ == Snippets && goto_.selected < (int)goto_.data.size()) {
                        size_t snippetIndex = static_cast<size_t>(std::strtoull(goto_.data[goto_.selected].c_str(), nullptr, 10));
                        goto_.active = false;
                        insertSnippetByIndex(snippetIndex);
                        continue;
                    }
                    if (gotoMode_ == ColorSchemes && goto_.selected < (int)goto_.data.size()) {
                        std::string path = goto_.data[goto_.selected];
                        goto_.active = false;
                        applyColorScheme(path);
                        continue;
                    }
                    if (gotoMode_ == UiThemes && goto_.selected < (int)goto_.data.size()) {
                        std::string value = goto_.data[goto_.selected];
                        goto_.active = false;
                        setUiTheme(value);
                        continue;
                    }
                    if (gotoMode_ == Builds && goto_.selected < (int)goto_.data.size()) {
                        size_t choice = static_cast<size_t>(std::strtoull(goto_.data[goto_.selected].c_str(), nullptr, 10));
                        goto_.active = false;
                        runBuildChoice(choice);
                        continue;
                    }
                    if (gotoMode_ == Symbols) {
                        if (goto_.selected < (int)goto_.subtexts.size()) {
                            size_t ln = static_cast<size_t>(std::strtoull(goto_.subtexts[goto_.selected].c_str() + 5, nullptr, 10));
                            if (ln > 0) { selections_.clear(); selections_.emplace_back(lineStartForLine(ln - 1)); }
                        }
                        goto_.active = false; ensureCursorVisible(); continue;
                    }
                    if (gotoMode_ == Words) {
                        // jump to word occurrence
                        size_t pos = textBuffer.find(goto_.items[goto_.selected]);
                        if (pos != std::string::npos) { selections_[0].anchor = selections_[0].cursor = pos; ensureCursorVisible(); }
                        goto_.active = false; continue;
                    }
                    // files — check if it's an open tab or sidebar file
                    bool goto_next = false;
                    for (auto& tab : tabs_) {
                        if (tab.fileName == goto_.items[goto_.selected]) {
                            size_t idx = &tab - tabs_.data();
                            switchToTab(idx);
                            goto_.active = false;
                            goto_next = true; break;
                        }
                    }
                    if (goto_next) { goto_next = false; continue; }
                    if (!sidebarRoot_.empty()) {
                        try {
                            for (auto& entry : fs::recursive_directory_iterator(sidebarRoot_)) {
                                if (!entry.is_directory() && entry.path().filename().string() == goto_.items[goto_.selected]) {
                                    openFile(entry.path().string()); break;
                                }
                            }
                        } catch (...) {}
                    }
                }
                goto_.active = false; continue;
            }
            if (sym == SDLK_UP) { if (goto_.selected > 0) --goto_.selected; continue; }
            if (sym == SDLK_DOWN) { if (goto_.selected < (int)goto_.items.size() - 1) ++goto_.selected; continue; }
            if (LineEdit::key(goto_.query, goto_.cur, goto_.anc, e.key) == 2) updateGotoResults();
            continue;
        }
        if (goto_.active && e.type == SDL_TEXTINPUT) { LineEdit::insert(goto_.query, goto_.cur, goto_.anc, e.text.text); updateGotoResults(); continue; }
        // menu bar
        int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
        if (titlebar_->handleEvent(e, window_)) continue;
        { int tbww,tbwh; SDL_GetWindowSize(window_,&tbww,&tbwh); if (handleTabBarEvent(e,(float)tbww,titlebar_->height())) continue; }
        if (commandPalette_.active) {
            float ow = std::max(260.f, std::min(560.f, (float)ww - 48.f));
            float ox = ((float)ww - ow) / 2.f, oy = titlebar_->height() + tabBarH_ + 36.f;
            float rowH = 24.f, listY = oy + 38.f;
            int visibleRows = std::min(12, std::max(0, (int)commandPalette_.results.size() - commandPalette_.scroll));
            float panelH = 38.f + visibleRows * rowH + 4.f;
            float listH = visibleRows * rowH;
            int maxScroll = std::max(0, (int)commandPalette_.results.size() - 12);
            float trackX = ox + ow - 6.f;
            float thumbH = std::max(20.f, listH * (12.f / (float)std::max(1, (int)commandPalette_.results.size())));
            if (thumbH > listH) thumbH = listH;
            float thumbY = listY + (maxScroll > 0 ? ((float)commandPalette_.scroll / maxScroll) * (listH - thumbH) : 0.f);
            auto setPaletteScroll = [&](float my) {
                float usable = listH - thumbH;
                float rel = usable > 0.f ? (my - listY - commandPalette_.scrollbarDragOffset) / usable : 0.f;
                commandPalette_.scroll = std::clamp((int)std::lround(rel * maxScroll), 0, maxScroll);
            };
            if (e.type == SDL_MOUSEMOTION) {
                float mx = (float)e.motion.x, my = (float)e.motion.y;
                SDL_SetCursor(SDL_GetDefaultCursor());
                commandPalette_.hover = -1;
                if (commandPalette_.scrollbarDragging) setPaletteScroll(my);
                else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int row = (int)((my - listY) / rowH);
                    int idx = commandPalette_.scroll + row;
                    if (idx >= 0 && idx < (int)commandPalette_.results.size()) {
                        commandPalette_.hover = idx;
                        commandPalette_.selected = idx;
                    }
                }
                continue;
            }
            if (e.type == SDL_MOUSEWHEEL) {
                commandPalette_.scroll -= e.wheel.y * 3;
                if (commandPalette_.scroll < 0) commandPalette_.scroll = 0;
                if (commandPalette_.scroll > maxScroll) commandPalette_.scroll = maxScroll;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                commandPalette_.scrollbarDragging = false;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                if (mx >= ox && mx < ox + ow && my >= oy && my < oy + 38.f) {   // the input row: place the caret, start a drag
                    inputDragX_ = ox + 42.f;
                    size_t pos = LineEdit::offsetAtX(commandPalette_.query, mx - inputDragX_, [&](const std::string& s) { return fontAtlas().measureText(s); });
                    if (e.button.clicks >= 2) LineEdit::selectWordAt(commandPalette_.query, pos, commandPalette_.cursor, commandPalette_.anchor);
                    else { commandPalette_.cursor = pos; if (!(SDL_GetModState() & KMOD_SHIFT)) commandPalette_.anchor = pos; inputDrag_ = 3; }
                    continue;
                }
                if (maxScroll > 0 && mx >= trackX - 4.f && mx <= ox + ow && my >= listY && my < listY + listH) {
                    commandPalette_.scrollbarDragging = true;
                    commandPalette_.scrollbarDragOffset = my >= thumbY && my <= thumbY + thumbH ? my - thumbY : thumbH * 0.5f;
                    setPaletteScroll(my);
                } else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int row = (int)((my - listY) / rowH);
                    int resultIndex = commandPalette_.scroll + row;
                    if (resultIndex >= 0 && resultIndex < (int)commandPalette_.results.size()) {
                        int commandIndex = commandPalette_.results[resultIndex];
                        commandPalette_.active = false;
                        executePaletteCommand(commandIndex);
                    }
                } else if (mx < ox || mx > ox + ow || my < oy || my > oy + panelH) {
                    commandPalette_.active = false;
                }
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEWHEEL) continue;
        }
        auto statusPopupWidth = [&]() {
            float popW = 240.f;
            if (statusPopup_ == StatusPopup::Indent) {
                const char* indentItems[] = {"Indent Using Spaces","Indent Using Tabs","Tab Width: 2","Tab Width: 4","Tab Width: 8","Convert Indentation to Spaces","Convert Indentation to Tabs","Detect Indentation"};
                for (auto item : indentItems) popW = std::max(popW, fontAtlas().measureText(item) + 48.f);
            } else if (statusPopup_ == StatusPopup::Syntax) {
                int rows = std::min(syntaxLangCount - popupScroll_, 18);
                for (int row = 0; row < rows; ++row) {
                    int i = popupScroll_ + row;
                    if (i >= 0 && i < syntaxLangCount) popW = std::max(popW, fontAtlas().measureText(syntaxLanguages[i]) + 48.f);
                }
            }
            return popW;
        };
        if (statusPopup_ != StatusPopup::None) {
            if (e.type == SDL_MOUSEMOTION) {
                int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
                float popW = statusPopupWidth(), popH = itemCount * 24.f + 4.f;
                if (e.motion.x >= popupX_ && e.motion.x <= popupX_ + popW && e.motion.y >= popupY_ && e.motion.y <= popupY_ + popH) {
                    int idx = (int)std::floor((e.motion.y - popupY_ - 2.f) / 24.f);
                    if (idx < 0) idx = 0;
                    if (idx >= itemCount) idx = itemCount - 1;
                    popupSelected_ = idx;
                } else popupSelected_ = -1;
                continue;
            }
            if (e.type == SDL_MOUSEWHEEL) {
                if (statusPopup_ == StatusPopup::Syntax) {
                    popupScroll_ -= e.wheel.y;
                    int maxScroll = std::max(0, syntaxLangCount - 18);
                    if (popupScroll_ < 0) popupScroll_ = 0;
                    if (popupScroll_ > maxScroll) popupScroll_ = maxScroll;
                }
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
                float popW = statusPopupWidth(), popH = itemCount * 24.f + 4.f;
                if (mx >= popupX_ && mx <= popupX_ + popW && my >= popupY_ && my <= popupY_ + popH) {
                    int idx = (int)std::floor((my - popupY_ - 2.f) / 24.f);
                    if (statusPopup_ == StatusPopup::Syntax) idx += popupScroll_;
                    if (idx >= 0 && idx < (statusPopup_ == StatusPopup::Indent ? 8 : syntaxLangCount)) {
                        if (statusPopup_ == StatusPopup::Indent) {
                            if (idx == 0) { useTabs_ = false; syntax_->setUseTabs(false); SettingsManager::instance().set("translate_tabs_to_spaces", true); SettingsManager::instance().save(); }
                            else if (idx == 1) { useTabs_ = true; syntax_->setUseTabs(true); SettingsManager::instance().set("translate_tabs_to_spaces", false); SettingsManager::instance().save(); }
                            else if (idx == 2) { tabSize_ = 2; syntax_->setTabSize(2); SettingsManager::instance().set("tab_size", 2); SettingsManager::instance().save(); }
                            else if (idx == 3) { tabSize_ = 4; syntax_->setTabSize(4); SettingsManager::instance().set("tab_size", 4); SettingsManager::instance().save(); }
                            else if (idx == 4) { tabSize_ = 8; syntax_->setTabSize(8); SettingsManager::instance().set("tab_size", 8); SettingsManager::instance().save(); }
                            else if (idx == 5) convertIndentation(true);
                            else if (idx == 6) convertIndentation(false);
                            else if (idx == 7) guessIndent();
                        } else {
                            if (std::string(syntaxLanguages[idx]) == "Automatic") {
                                if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName.clear();
                                detectSyntax();
                            } else {
                                syntax_->setLanguageByName(syntaxLanguages[idx]);
                                if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName = syntaxLanguages[idx];
                            }
                            syntaxLangIndex_ = idx;
                            syntaxDirty_ = true; indentsDirty_ = true;
                            syntax_->parse(textBuffer);
                        }
                    }
                } else {
                    statusPopup_ = StatusPopup::None;
                }
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP) continue;
        }
        if (pluginInputPanel_.active &&
            (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION)) {
            float ow = std::max(320.f, std::min(620.f, (float)ww - 48.f));
            float ox = ((float)ww - ow) / 2.f, oy = titlebar_->height() + tabBarH_ + 36.f;
            float panelH = 84.f;
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                if (mx < ox || mx > ox + ow || my < oy || my > oy + panelH) finishPluginInputPanel(false);
                continue;
            }
            continue;
        }
        if (pluginQuickPanel_.active &&
            (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEWHEEL)) {
            bool rich = pluginQuickPanel_.rich;
            float ow = rich ? std::max(360.f, std::min(600.f, (float)ww - 96.f)) : std::max(260.f, std::min(560.f, (float)ww - 48.f));
            float ox = ((float)ww - ow) / 2.f, oy = titlebar_->height() + tabBarH_ + 36.f;
            float rowH = rich ? 66.f : 28.f, headerH = rich ? 42.f : 38.f, listY = oy + headerH;
            int rows = rich ? 4 : 12;
            int visibleRows = std::min(rows, std::max(0, (int)pluginQuickPanel_.results.size() - pluginQuickPanel_.scroll));
            float panelH = headerH + visibleRows * rowH + 4.f;
            float listH = visibleRows * rowH;
            int maxScroll = std::max(0, (int)pluginQuickPanel_.results.size() - rows);
            float trackX = ox + ow - 6.f;
            float thumbH = listH > 0.f ? std::max(20.f, listH * (rows / (float)std::max(1, (int)pluginQuickPanel_.results.size()))) : 0.f;
            if (thumbH > listH) thumbH = listH;
            float thumbY = listY + (maxScroll > 0 ? ((float)pluginQuickPanel_.scroll / maxScroll) * (listH - thumbH) : 0.f);
            auto setQuickPanelScroll = [&](float my) {
                float usable = listH - thumbH;
                float rel = usable > 0.f ? (my - listY - pluginQuickPanel_.scrollbarDragOffset) / usable : 0.f;
                pluginQuickPanel_.scroll = std::clamp((int)std::lround(rel * maxScroll), 0, maxScroll);
            };
            if (e.type == SDL_MOUSEMOTION) {
                float mx = (float)e.motion.x, my = (float)e.motion.y;
                SDL_SetCursor(SDL_GetDefaultCursor());
                if (pluginQuickPanel_.scrollbarDragging) setQuickPanelScroll(my);
                else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int row = (int)((my - listY) / rowH);
                    int idx = pluginQuickPanel_.scroll + row;
                    if (idx >= 0 && idx < (int)pluginQuickPanel_.results.size()) pluginQuickPanel_.selected = idx;
                }
                continue;
            }
            if (e.type == SDL_MOUSEWHEEL) {
                pluginQuickPanel_.scroll -= e.wheel.y * 3;
                if (pluginQuickPanel_.scroll < 0) pluginQuickPanel_.scroll = 0;
                if (pluginQuickPanel_.scroll > maxScroll) pluginQuickPanel_.scroll = maxScroll;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                pluginQuickPanel_.scrollbarDragging = false;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                if (maxScroll > 0 && mx >= trackX - 4.f && mx <= ox + ow && my >= listY && my < listY + listH) {
                    pluginQuickPanel_.scrollbarDragging = true;
                    pluginQuickPanel_.scrollbarDragOffset = my >= thumbY && my <= thumbY + thumbH ? my - thumbY : thumbH * 0.5f;
                    setQuickPanelScroll(my);
                } else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int row = (int)((my - listY) / rowH);
                    int idx = pluginQuickPanel_.scroll + row;
                    if (idx >= 0 && idx < (int)pluginQuickPanel_.results.size()) {
                        int itemIndex = pluginQuickPanel_.results[idx];
                        bool linkRow = rich && my >= listY + row * rowH + 38.f && my <= listY + row * rowH + 59.f;
                        if (linkRow && itemIndex < (int)pluginQuickPanel_.details.size() && pluginQuickPanel_.details[itemIndex].size() > 1 &&
                            itemIndex < (int)pluginQuickPanel_.linkTexts.size() && itemIndex < (int)pluginQuickPanel_.linkUrls.size() && !pluginQuickPanel_.linkUrls[itemIndex].empty()) {
                            float linkX = ox + 16.f + uiFontAtlas().measureText(pluginQuickPanel_.details[itemIndex][1]) * 0.85f;
                            float linkW = uiFontAtlas().measureText(pluginQuickPanel_.linkTexts[itemIndex]) * 0.85f;
                            if (mx >= linkX && mx <= linkX + linkW) { SDL_OpenURL(pluginQuickPanel_.linkUrls[itemIndex].c_str()); continue; }
                        }
                        finishPluginQuickPanel(itemIndex);
                    }
                } else if (mx < ox || mx > ox + ow || my < oy || my > oy + panelH) {
                    finishPluginQuickPanel(-1);
                }
                continue;
            }
            continue;
        }
        if (consoleOpen_ && e.type == SDL_MOUSEWHEEL) {
            SDL_GetWindowSize(window_, &ww, &wh);
            float sbH = statusbar_->height();
            float consoleTop = (float)wh - sbH - consoleH_;
            if ((float)mouseY_ >= consoleTop && (float)mouseY_ <= (float)wh - sbH) {
                float lineStep = fontAtlas().lineHeight();
                int visibleLines = std::max(1, (int)((consoleH_ - 8.f) / lineStep));
                int lineCount = 1;
                for (char c : consoleBuffer_) if (c == '\n') ++lineCount;
                float maxBack = (float)std::max(0, lineCount - visibleLines);
                consoleScrollY_ += (float)e.wheel.y * 3.f;
                if (consoleScrollY_ < 0.f) consoleScrollY_ = 0.f;
                if (consoleScrollY_ > maxBack) consoleScrollY_ = maxBack;
                continue;
            }
        }
        if (commandPalette_.active &&
            (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEWHEEL)) {
            float ow = std::max(260.f, std::min(560.f, (float)ww - 48.f));
            float headerH = 38.f, rowH = 24.f, ox = ((float)ww - ow) / 2.f, oy = titlebar_->height() + tabBarH_ + 36.f;
            int total = (int)commandPalette_.results.size(), rows = 12, maxScroll = std::max(0, total - rows);
            float listY = oy + headerH, listH = rows * rowH, trackX = ox + ow - 6.f;
            float thumbH = std::max(20.f, listH * (rows / (float)std::max(1, total)));
            if (thumbH > listH) thumbH = listH;
            float thumbY = listY + (maxScroll > 0 ? ((float)commandPalette_.scroll / maxScroll) * (listH - thumbH) : 0.f);
            auto setPaletteScroll = [&](float my) {
                float usable = listH - thumbH;
                float rel = usable > 0.f ? (my - listY - commandPalette_.scrollbarDragOffset) / usable : 0.f;
                commandPalette_.scroll = std::clamp((int)std::lround(rel * maxScroll), 0, maxScroll);
            };
            if (e.type == SDL_MOUSEMOTION) {
                float mx = (float)e.motion.x, my = (float)e.motion.y;
                SDL_SetCursor(SDL_GetDefaultCursor());
                if (commandPalette_.scrollbarDragging) setPaletteScroll(my);
                else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int index = commandPalette_.scroll + (int)((my - listY) / rowH);
                    if (index >= 0 && index < total) commandPalette_.selected = index;
                }
                continue;
            }
            if (e.type == SDL_MOUSEWHEEL) {
                commandPalette_.scroll = std::clamp(commandPalette_.scroll - e.wheel.y * 3, 0, maxScroll);
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
                commandPalette_.scrollbarDragging = false;
                continue;
            }
            if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
                float mx = (float)e.button.x, my = (float)e.button.y;
                if (mx >= ox && mx < ox + ow && my >= oy && my < oy + 38.f) {   // the input row: place the caret, start a drag
                    inputDragX_ = ox + 42.f;
                    size_t pos = LineEdit::offsetAtX(commandPalette_.query, mx - inputDragX_, [&](const std::string& s) { return fontAtlas().measureText(s); });
                    if (e.button.clicks >= 2) LineEdit::selectWordAt(commandPalette_.query, pos, commandPalette_.cursor, commandPalette_.anchor);
                    else { commandPalette_.cursor = pos; if (!(SDL_GetModState() & KMOD_SHIFT)) commandPalette_.anchor = pos; inputDrag_ = 3; }
                    continue;
                }
                if (maxScroll > 0 && mx >= trackX - 4.f && mx <= ox + ow && my >= listY && my < listY + listH) {
                    commandPalette_.scrollbarDragging = true;
                    commandPalette_.scrollbarDragOffset = my >= thumbY && my <= thumbY + thumbH ? my - thumbY : thumbH * 0.5f;
                    setPaletteScroll(my);
                } else if (mx >= ox && mx < trackX - 2.f && my >= listY && my < listY + listH) {
                    int index = commandPalette_.scroll + (int)((my - listY) / rowH);
                    if (index >= 0 && index < total) commandPalette_.selected = index;
                }
                continue;
            }
        }
        if (goto_.active && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
            float gow = 400.f, gox = ((float)ww - gow) / 2.f, goy = titlebar_->height() + tabBarH_ + 20.f;
            float mx = (float)e.button.x, my = (float)e.button.y;
            if (mx >= gox && mx < gox + gow && my >= goy && my < goy + 28.f) {
                inputDragX_ = gox + 8.f + fontAtlas().measureText("Goto: ");
                size_t pos = LineEdit::offsetAtX(goto_.query, mx - inputDragX_, [&](const std::string& s) { return fontAtlas().measureText(s); });
                if (e.button.clicks >= 2) LineEdit::selectWordAt(goto_.query, pos, goto_.cur, goto_.anc);
                else { goto_.cur = pos; if (!(SDL_GetModState() & KMOD_SHIFT)) goto_.anc = pos; inputDrag_ = 4; }
                continue;
            }
        }
        if ((goto_.active || commandPalette_.active || (acActive_ && !acItems_.empty())) &&
            (e.type == SDL_MOUSEBUTTONDOWN || e.type == SDL_MOUSEBUTTONUP || e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEWHEEL)) {
            continue;
        }
        if (find_.active && e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
            float sbH = statusbar_->height();
            float rowH = 28.f, barH = find_.replaceActive ? rowH * 2.f : rowH;
            float barY = (float)wh - sbH - barH;
            float mx = (float)e.button.x, my = (float)e.button.y;
            findEditorFocus_ = !(my >= barY && my < barY + barH);   // a click in the editor hands the keyboard back to it
            if (my >= barY && my < barY + barH) {
                float panelW = (float)ww;
                float fieldH = 24.f;
                float toggleX = 18.f;
                float findLabelX = find_.replaceActive ? 186.f : 154.f;
                float fieldX = findLabelX + 48.f;
                float closeButtonW = 24.f;
                float closeX = panelW - closeButtonW - 8.f;
                auto bw = [&](const char* text) { return std::max(54.f, fontAtlas().measureText(text) + 28.f); };
                float findW = bw("Find");
                float findPrevW = bw("Find Prev");
                float findAllW = bw("Find All");
                float replaceW = bw("Replace");
                float replaceAllW = bw("Replace All");
                float gap = 1.f;
                float replaceLeftW = std::max(findW, findAllW);
                float replaceColumnW = std::max(replaceW, replaceAllW);
                float actionW = find_.replaceActive ? replaceLeftW + gap + replaceColumnW : findW + gap + findPrevW + gap + findAllW;
                float fieldW = std::max(150.f, closeX - fieldX - actionW - 10.f);
                float fy = barY + 2.f;
                float findButtonX = fieldX + fieldW + 8.f;
                auto inRect = [&](float x, float y, float w, float h) { return mx >= x && mx < x + w && my >= y && my < y + h; };
                if (inRect(toggleX, fy, 28.f, fieldH)) { find_.regex = !find_.regex; findAllMatches(); continue; }
                if (inRect(toggleX + 34.f, fy, 28.f, fieldH)) { find_.caseSensitive = !find_.caseSensitive; findAllMatches(); continue; }
                if (inRect(toggleX + 68.f, fy, 28.f, fieldH)) { find_.wholeWord = !find_.wholeWord; findAllMatches(); continue; }
                auto placeCaret = [&](int which, std::string& text, size_t& cur, size_t& anc) {
                    inputDragX_ = fieldX + 6.f;
                    size_t pos = LineEdit::offsetAtX(text, mx - inputDragX_, [&](const std::string& s) { return fontAtlas().measureText(s); });
                    if (e.button.clicks >= 2) LineEdit::selectWordAt(text, pos, cur, anc);
                    else { cur = pos; if (!(SDL_GetModState() & KMOD_SHIFT)) anc = pos; inputDrag_ = which; }
                };
                if (inRect(fieldX, fy, fieldW, fieldH)) { findFocus_ = 0; placeCaret(1, find_.query, find_.qCur, find_.qAnc); continue; }
                if (inRect(findButtonX, fy, find_.replaceActive ? replaceLeftW : findW, fieldH)) {
                    if (!find_.matches.empty()) {
                        find_.currentMatch = (find_.currentMatch + 1) % find_.matches.size();
                        selections_[0].anchor = selections_[0].cursor = find_.matches[find_.currentMatch];
                        ensureCursorVisible();
                    }
                    continue;
                }
                if (!find_.replaceActive && inRect(findButtonX + findW + gap, fy, findPrevW, fieldH)) {
                    if (!find_.matches.empty()) {
                        find_.currentMatch = (find_.currentMatch + find_.matches.size() - 1) % find_.matches.size();
                        selections_[0].anchor = selections_[0].cursor = find_.matches[find_.currentMatch];
                        ensureCursorVisible();
                    }
                    continue;
                }
                if (find_.replaceActive && inRect(findButtonX + replaceLeftW + gap, fy, replaceColumnW, fieldH)) { doReplace(); continue; }
                if (!find_.replaceActive && inRect(findButtonX + findW + gap + findPrevW + gap, fy, findAllW, fieldH)) {
                    if (!find_.matches.empty()) {
                        selections_.clear();
                        size_t qLen = std::max<size_t>(1, find_.query.size());
                        for (size_t m : find_.matches) selections_.emplace_back(m, std::min(textBuffer.size(), m + qLen));
                        find_.currentMatch = 0;
                        ensureCursorVisible();
                    }
                    continue;
                }
                if (inRect(closeX, fy, closeButtonW, fieldH)) { find_.active = false; continue; }
                if (find_.replaceActive) {
                    float rfy = barY + rowH + 2.f;
                    if (inRect(toggleX, rfy, 28.f, fieldH)) continue;
                    if (inRect(toggleX + 34.f, rfy, 28.f, fieldH)) continue;
                    if (inRect(fieldX, rfy, fieldW, fieldH)) { findFocus_ = 1; placeCaret(2, find_.replace, find_.rCur, find_.rAnc); continue; }
                    if (inRect(findButtonX, rfy, replaceLeftW, fieldH)) {
                        if (!find_.matches.empty()) {
                            selections_.clear();
                            size_t qLen = std::max<size_t>(1, find_.query.size());
                            for (size_t m : find_.matches) selections_.emplace_back(m, std::min(textBuffer.size(), m + qLen));
                            find_.currentMatch = 0;
                            ensureCursorVisible();
                        }
                        continue;
                    }
                    if (inRect(findButtonX + replaceLeftW + gap, rfy, replaceColumnW, fieldH)) { doReplaceAll(); continue; }
                }
                continue;
            }
        }
        if (editorContextOpen_ && (e.type == SDL_MOUSEMOTION || e.type == SDL_MOUSEBUTTONDOWN)) {
            float mx = e.type == SDL_MOUSEMOTION ? (float)e.motion.x : (float)e.button.x;
            float my = e.type == SDL_MOUSEMOTION ? (float)e.motion.y : (float)e.button.y;
            float itemH = 24.f, popW = 260.f, popH = 4.f + editorContextItems_.size() * itemH;
            bool inside = mx >= editorContextX_ && mx <= editorContextX_ + popW && my >= editorContextY_ && my <= editorContextY_ + popH;
            int idx = inside ? (int)((my - editorContextY_ - 2.f) / itemH) : -1;
            if (idx >= (int)editorContextItems_.size() || (idx >= 0 && editorContextItems_[idx].separator)) idx = -1;
            if (e.type == SDL_MOUSEMOTION) { editorContextHover_ = idx; continue; }
            editorContextOpen_ = false;
            if (idx >= 0) {
                switch (editorContextItems_[idx].action) {
                    case 0: cutSelectionOrLine(); break;
                    case 1: copySelectionOrLine(); break;
                    case 2: pasteClipboard(false); break;
                    case 3: commandSelectAll(); break;
                    case 4: gotoDefinition(); break;
                    case 5: toggleLineComment(); break;
                    case 6: reindent(); break;
                }
            }
            continue;
        }
        if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 3 && !commandPalette_.active && !goto_.active) {
            float tbH = titlebar_->height() + tabBarH_, sbH = statusbar_->height();
            float sbOff = sidebarVisible_ ? sidebarWidth_ : 0.f;
            float gutterW = sbOff + gutter_->width(), textX = gutterW + 8.f;
            float mx = (float)e.button.x, my = (float)e.button.y;
            if (my > tbH && my < wh - sbH && mx >= gutterW) {
                float lineStep = fontAtlas().lineHeight();
                float clickY = my + scrollY_ - (tbH + fontAtlas().ascent() + 5.0f);
                size_t clickLine = clickY > 0.f ? (size_t)std::floor(clickY / lineStep) : 0;
                if (clickLine >= totalLines()) clickLine = totalLines() - 1;
                size_t ls = lineStartForLine(clickLine), le = lineEnd(ls);
                size_t pos = ls + byteOffsetForRenderedX(fontAtlas(), std::string_view(textBuffer.data() + ls, le - ls), mx - textX + scrollX_);
                bool inSel = false;
                for (auto& s : selections_) if (s.hasSelection() && pos >= s.min() && pos <= s.max()) inSel = true;
                if (!inSel) { selections_.clear(); selections_.emplace_back(pos); }
                editorContextItems_.clear();
                editorContextItems_.push_back({"Cut", 0});
                editorContextItems_.push_back({"Copy", 1});
                editorContextItems_.push_back({"Paste", 2});
                editorContextItems_.push_back({"", -1, true});
                editorContextItems_.push_back({"Select All", 3});
                editorContextItems_.push_back({"", -1, true});
                editorContextItems_.push_back({"Go to Definition", 4});
                editorContextItems_.push_back({"Toggle Comment", 5});
                editorContextItems_.push_back({"Reindent Lines", 6});
                float popH = 4.f + editorContextItems_.size() * 24.f;
                editorContextX_ = std::min(mx, (float)ww - 262.f);
                editorContextY_ = std::min(my, (float)wh - popH - 2.f);
                editorContextHover_ = -1;
                editorContextOpen_ = true;
                tabDropdownOpen_ = false; tabContextOpen_ = false; sidebarContextOpen_ = false; statusPopup_ = StatusPopup::None; acActive_ = false;
                continue;
            }
        }
        if (handleSidebarEvent(e, (float)wh, titlebar_->height() + tabBarH_, statusbar_->height())) continue;
#ifdef _WIN32
        // A native maximize (Win+Up, snapping to the top edge) would cover the taskbar on a borderless window; use the work area instead.
        if (e.type == SDL_WINDOWEVENT && e.window.event == SDL_WINDOWEVENT_MAXIMIZED && e.window.windowID == SDL_GetWindowID(window_)) {
            SDL_RestoreWindow(window_);
            if (!borderlessMaximized_) toggleMaximize();
        }
#endif
        if (e.type == SDL_WINDOWEVENT && (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED || e.window.event == SDL_WINDOWEVENT_RESIZED)) {
            SDL_GetWindowSize(window_, &ww, &wh); resizeRendererForWindow(window_); titlebar_->layout(ww); render();
        }
#ifdef _WIN32
        else if (e.type == SDL_SYSWMEVENT) {
            auto& msg = e.syswm.msg->msg.win;
            if (msg.msg == WM_NCLBUTTONDBLCLK && msg.wParam == HTCAPTION) {
                toggleMaximize();
                continue;
            }
            if (msg.msg == MorenoTabDropReadyMessage) {
                fs::path handoff = fs::path(paths_.localDir) / "DetachedTabs" /
                    (std::to_string(static_cast<DWORD>(msg.wParam)) + "-" + std::to_string(static_cast<DWORD>(msg.lParam)) + "-merge.json");
                importDetachedTabFromFile(handoff.string());
                continue;
            }
            if (msg.msg == MorenoTabDropPreviewMessage) {
                tabDropPreview_ = true;
                tabDropPreviewTick_ = SDL_GetTicks();
                POINT cursor{static_cast<LONG>(msg.wParam), static_cast<LONG>(msg.lParam)};
                ScreenToClient(reinterpret_cast<HWND>(nativeWindowHandle_), &cursor);
                tabDropPreviewX_ = static_cast<float>(cursor.x);
                continue;
            }
            if (msg.msg == WM_SIZING) { SDL_GetWindowSize(window_, &ww, &wh); resizeRendererForWindow(window_); titlebar_->layout(ww); render(); }
        }
#endif
        else if (e.type == SDL_MOUSEMOTION) {
            mouseX_ = e.motion.x; mouseY_ = e.motion.y;
            float tbH = titlebar_->height() + tabBarH_;
            float sbH = statusbar_->height();
            float findPanelH = find_.active ? (find_.replaceActive ? 62.f : 30.f) : 0.f;
            {   // rows: measure against the active pane, not the whole window
                size_t gc = std::max<size_t>(1, editorGroups_.size());
                if (gc > 1) {
                    PaneRect pane = paneRectFor(std::min(activeGroup_, gc - 1), gc, sidebarVisible_ ? sidebarWidth_ : 0.f, (float)ww, tbH, (float)wh - sbH);
                    float realBottom = (float)wh - sbH;
                    tbH = pane.t; sbH = (float)wh - pane.b;
                    if (pane.b < realBottom - 0.5f) findPanelH = 0.f;
                }
            }
            float lineStep = fontAtlas().lineHeight();
            float viewH = (float)wh - tbH - sbH - findPanelH;
            float contentH = totalLines() * lineStep;
            float scrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
            float maxScroll = contentH + scrollPad > viewH ? contentH + scrollPad - viewH : 0.f;
            bool drawMinimap = minimapVisible_;
            float mmX = (float)ww - (drawMinimap ? minimap_->width() : 0.f);
            float sbX = mmX - 10.f;
            scrollbarHovered_ = !drawMinimap && e.motion.x >= (int)sbX && e.motion.x < (int)mmX && e.motion.y >= (int)tbH && e.motion.y < wh - (int)(sbH + findPanelH);
            auto clampScroll = [&] { if (scrollY_ < 0.f) scrollY_ = 0.f; if (scrollY_ > maxScroll) scrollY_ = maxScroll; };
            float editorLeft = (sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width() + 8.f;
            float editorRight = mmX - (!drawMinimap ? 10.f : 0.f);
            bool overText = e.motion.x >= (int)editorLeft && e.motion.x < (int)editorRight && e.motion.y >= (int)tbH && e.motion.y < wh - (int)(sbH + findPanelH);
            bool overlayActive = pluginQuickPanel_.active || pluginInputPanel_.active || commandPalette_.active || goto_.active || (acActive_ && !acItems_.empty());
            bool onBars = scrollbarDragging_ || horizontalScrollbarDragging_ || minimapDragging_ || scrollbarHovered_ ||
                (!wordWrap_ && e.motion.y >= wh - (int)(sbH + findPanelH) - 12 && e.motion.y < wh - (int)(sbH + findPanelH) && maxLineWidth_ > editorRight - editorLeft);
            SDL_SetCursor(!overlayActive && overText && !onBars && textCursor_ ? textCursor_ : SDL_GetDefaultCursor());
            float editorW = editorRight - editorLeft;
            computeMaxLineWidth();
            float maxScrollX = (!wordWrap_ && editorW > 0.f) ? std::max(0.f, maxLineWidth_ - editorW) : 0.f;
            bool hVisible = maxScrollX > 0.f;
            horizontalScrollbarHovered_ = hVisible && e.motion.x >= (int)editorLeft && e.motion.x < (int)editorRight && e.motion.y >= wh - (int)(sbH + findPanelH) - 12 && e.motion.y < wh - (int)(sbH + findPanelH);
            if (scrollbarDragging_) {
                float thumbH = contentH > 0.f ? viewH * (viewH / contentH) : viewH;
                if (thumbH > viewH) thumbH = viewH;
                if (thumbH < 20.f) thumbH = 20.f;
                float usable = viewH - thumbH;
                float rel = usable > 0.f ? ((float)e.motion.y - tbH - scrollbarDragOffset_) / usable : 0.f;
                scrollY_ = rel * maxScroll; clampScroll(); continue;
            }
            if (horizontalScrollbarDragging_) {
                float regionW = editorW;
                float thumbW = std::max(20.f, regionW * (regionW / maxLineWidth_));
                if (thumbW > regionW) thumbW = regionW;
                float usable = regionW - thumbW;
                float rel = usable > 0.f ? ((float)e.motion.x - editorLeft - horizontalScrollbarDragOffset_) / usable : 0.f;
                scrollX_ = rel * maxScrollX;
                if (scrollX_ < 0.f) scrollX_ = 0.f;
                if (scrollX_ > maxScrollX) scrollX_ = maxScrollX;
                continue;
            }
            if (minimapDragging_) {
                float minimapH = viewH;
                float vpH = minimapH * 0.15f;
                float scale = minimapH > vpH ? maxScroll / (minimapH - vpH) : 0.f;
                scrollY_ = minimapDragStartScrollY_ + ((float)e.motion.y - minimapDragStartY_) * scale;
                clampScroll();
                continue;
            }
            if (dragTextPending_) {
                if (std::abs(e.motion.x - dragStartX_) + std::abs(e.motion.y - dragStartY_) > 4) dragTextActive_ = true;
                continue;
            }
            if (selecting_) {
                float textOriginY = tbH + fontAtlas().ascent() + 5.0f;
                if (boxSelActive_) {
                    float sidebarOffset = sidebarVisible_ ? sidebarWidth_ : 0.f;
                    float gutterW = sidebarOffset + gutter_->width(), textX = gutterW + 8.0f;
                    float clickY = (float)e.motion.y + scrollY_ - textOriginY;
                    int endLine = clickY > 0.f ? (int)std::floor(clickY / lineStep) : 0;
                    if (endLine >= (int)totalLines()) endLine = (int)totalLines() - 1;
                    float charW = std::max(1.f, fontAtlas().measureText(" "));
                    boxSelEndCol_ = std::max(0, (int)std::floor(((float)e.motion.x - textX + scrollX_) / charW));
                    boxSelEndLine_ = endLine;
                    int minLine = std::min(boxSelStartLine_, boxSelEndLine_);
                    int maxLine = std::max(boxSelStartLine_, boxSelEndLine_);
                    int minCol = std::min(boxSelStartCol_, boxSelEndCol_);
                    int maxCol = std::max(boxSelStartCol_, boxSelEndCol_);
                    selections_.clear();
                    for (int ln = minLine; ln <= maxLine; ++ln) {
                        size_t ls = lineStartForLine(ln), le = lineEnd(ls);
                        std::string_view lt(textBuffer.data() + ls, le - ls);
                        size_t colA = 0, colB = 0; int vc = 0;
                        for (size_t i = 0; i < lt.size();) {
                            uint32_t cp = (uint8_t)lt[i]; int b = 1;
                            if (cp>=0xF0) b=4; else if (cp>=0xE0) b=3; else if (cp>=0xC0) b=2;
                            int step = (cp=='\t') ? tabSize_ : 1;
                            if (vc == minCol) colA = i;
                            if (vc + step > maxCol) { colB = i; break; }
                            vc += step; i += b;
                        }
                        if (colA == 0 && minCol > 0) colA = lt.size();
                        if (colB == 0) colB = lt.size();
                        selections_.emplace_back(ls + colA, ls + colB);
                    }
                    continue;
                }
                float sidebarOffset = sidebarVisible_ ? sidebarWidth_ : 0.f;
                float gutterW = sidebarOffset + gutter_->width(), textX = gutterW + 8.0f;
                float clickY = (float)e.motion.y + scrollY_ - textOriginY;
                size_t clickLine = clickY > 0.f ? (size_t)std::floor(clickY / lineStep) : 0;
                if (clickLine >= totalLines()) clickLine = totalLines() - 1;
                size_t ls = lineStartForLine(clickLine), le = lineEnd(ls);
                std::string_view lt(textBuffer.data() + ls, le - ls);
                size_t col = byteOffsetForRenderedX(fontAtlas(), lt, (float)e.motion.x - textX + scrollX_);
                size_t pos = ls + col;
                if (clickUnit_ == 1) selections_[0].cursor = pos;
                else {
                    size_t a = pos, b = pos;
                    if (clickUnit_ == 2) {
                        auto wc = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
                        while (a > ls && wc(textBuffer[a - 1])) --a;
                        while (b < le && wc(textBuffer[b])) ++b;
                    } else { a = ls; b = le < textBuffer.size() ? le + 1 : le; }
                    if (pos < clickLo_) { selections_[0].anchor = clickHi_; selections_[0].cursor = a; }
                    else { selections_[0].anchor = clickLo_; selections_[0].cursor = std::max(b, clickHi_); }
                }
                ensureCursorVisible();
                continue;
            }
            if (statusPopup_ != StatusPopup::None) {
            int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
            float popW = 240.f, popH = itemCount * 24.f + 4.f;
            if (e.motion.x >= popupX_ && e.motion.x <= popupX_ + popW && e.motion.y >= popupY_ && e.motion.y <= popupY_ + popH) {
                int idx = (int)std::floor((e.motion.y - popupY_ - 2.f) / 24.f);
                if (idx < 0) idx = 0;
                if (idx >= itemCount) idx = itemCount - 1;
                popupSelected_ = idx;
            } else popupSelected_ = -1;
            }
        }
        else if (e.type == SDL_MOUSEWHEEL) {
            if (tabsVisible_ && mouseY_ >= (int)titlebar_->height() && mouseY_ < (int)(titlebar_->height() + tabBarH_)) {
                float d = e.wheel.x != 0 ? (float)e.wheel.x : -(float)e.wheel.y;
                tabScrollX_ = std::max(0.f, tabScrollX_ + d * 60.f);   // the upper end is clamped when the bar is drawn
                continue;
            }
            if (statusPopup_ == StatusPopup::Syntax) {
                popupScroll_ -= e.wheel.y;
                int maxScroll = std::max(0, syntaxLangCount - 18);
                if (popupScroll_ < 0) popupScroll_ = 0;
                if (popupScroll_ > maxScroll) popupScroll_ = maxScroll;
                continue;
            }
            float lineStep = fontAtlas().lineHeight();
            if (e.wheel.direction == SDL_MOUSEWHEEL_NORMAL && (SDL_GetModState() & KMOD_CTRL) && e.wheel.y != 0) {
                if (sidebarVisible_ && mouseX_ >= 0 && mouseX_ < sidebarWidth_) {
                    sidebarFontSize_ = std::clamp(sidebarFontSize_ + e.wheel.y, 7, 44);
                    auto& settings = SettingsManager::instance();
                    settings.set("sidebar_font_size", sidebarFontSize_);
                    settings.save();
                    continue;
                }
                int nextFontSize = std::clamp(fontSize_ + e.wheel.y, 8, 48);
                if (nextFontSize != fontSize_) {
                    size_t cursorLine = lineOfPos(selections_[0].cursor);
                    float cursorOffset = cursorLine * lineStep - scrollY_;
                    std::string fontPath = findMonospaceFont();
                    if (!fontPath.empty()) {
                        fontAtlas().destroy();
                        if (fontAtlas().init(fontPath, nextFontSize, getWindowBackingScale(window_), fontBold_)) {
                            fontSize_ = nextFontSize;
                            scrollY_ = std::max(0.f, cursorLine * fontAtlas().lineHeight() - cursorOffset);
                            maxLineWidthDirty_ = true;
                            visualLines_.clear();
                            auto& settings = SettingsManager::instance();
                            settings.set("font_size", fontSize_);
                            settings.save();
                        }
                    }
                }
                continue;
            }
            float contentH = totalLines() * lineStep + 100;
            SDL_GetWindowSize(window_, &ww, &wh);
            if ((e.wheel.direction == SDL_MOUSEWHEEL_NORMAL) && (SDL_GetModState() & KMOD_SHIFT) && !wordWrap_) {
                float mmW = (minimapVisible_) ? minimap_->width() : 0.f;
                float editorW = (float)ww - mmW - 10.f - ((sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width() + 8.f);
                computeMaxLineWidth();
                float maxScrollX = std::max(0.f, maxLineWidth_ - editorW);
                scrollX_ -= e.wheel.y * 64.f;
                if (scrollX_ < 0.f) scrollX_ = 0.f;
                if (scrollX_ > maxScrollX) scrollX_ = maxScrollX;
                continue;
            }
            scrollY_ -= e.wheel.y * lineStep * 3;
            float maxS = contentH - (wh - titlebar_->height() - tabBarH_ - statusbar_->height());
            if (maxS < 0) maxS = 0;
            if (scrollY_ > maxS) scrollY_ = maxS;
            if (scrollY_ < 0) scrollY_ = 0;
        }
        else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 2) {
            SDL_GetWindowSize(window_, &ww, &wh);
            float editorTop = titlebar_->height() + tabBarH_;
            float editorLeft = (sidebarVisible_ ? sidebarWidth_ : 0.f) + gutter_->width();
            float editorBottom = (float)wh - statusbar_->height();
            if (autoScrollActive_) autoScrollActive_ = false;
            else if ((float)e.button.x >= editorLeft && (float)e.button.y >= editorTop && (float)e.button.y < editorBottom) {
                autoScrollActive_ = true;
                autoScrollAnchorX_ = (float)e.button.x;
                autoScrollAnchorY_ = (float)e.button.y;
                autoScrollLastTick_ = SDL_GetTicks();
            }
            continue;
        }
        else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1) {
            autoScrollActive_ = false;
            SDL_GetWindowSize(window_, &ww, &wh);
            float mx = (float)e.button.x, my = (float)e.button.y;
            float tbH = titlebar_->height() + tabBarH_;
            float lineStep = fontAtlas().lineHeight();
            float textOriginY = tbH + fontAtlas().ascent() + 5.0f;
            float sidebarOffset = sidebarVisible_ ? sidebarWidth_ : 0.f;
            float sbH = statusbar_->height();
            float findPanelH = find_.active ? (find_.replaceActive ? 62.f : 30.f) : 0.f;
            float fww = (float)ww, fwh = (float)wh;
            normalizeEditorGroups();
            size_t groupCount = std::max<size_t>(1, editorGroups_.size());
            float groupAreaLeft = sidebarOffset;
            float groupAreaW = std::max(1.f, fww - groupAreaLeft);
            size_t gridCols = 1, gridRows = 1;
            layoutGrid(groupCount, gridCols, gridRows);
            float groupW = gridCols > 1 ? groupAreaW / (float)gridCols : groupAreaW;
            if (groupCount > 1 && my >= tbH && my < fwh - sbH - findPanelH && mx >= groupAreaLeft) {
                size_t clickedGroup = activeGroup_;
                for (size_t g = 0; g < groupCount; ++g) {
                    PaneRect pr = paneRectFor(g, groupCount, groupAreaLeft, fww, tbH, fwh - sbH);
                    if (mx >= pr.l && mx < pr.r && my >= pr.t && my < pr.b) { clickedGroup = g; break; }
                }
                if (clickedGroup != activeGroup_ && clickedGroup < editorGroups_.size()) {
                    saveCurrentTab();
                    activeGroup_ = clickedGroup;
                    loadTab(editorGroups_[clickedGroup].tab);
                    continue;
                }
            }
            PaneRect activeRect = paneRectFor(std::min(activeGroup_, groupCount - 1), groupCount, groupAreaLeft, fww, tbH, fwh - sbH);
            float activePaneLeft = activeRect.l;
            float activePaneRight = activeRect.r;
            {   // from here on the active pane's top and bottom stand in for the window's
                float realBottom = fwh - sbH;
                tbH = activeRect.t; sbH = fwh - activeRect.b;
                textOriginY = tbH + fontAtlas().ascent() + 5.0f;
                if (activeRect.b < realBottom - 0.5f) findPanelH = 0.f;
            }
            bool drawMinimap = minimapVisible_ && groupW > 260.f;
            float mmW = drawMinimap ? std::min(minimap_->width(), std::max(0.f, groupW * 0.18f)) : 0.f;
            float mmX = activePaneRight - mmW;
            float sbX = mmX - 10.f;
            float gutterW = activePaneLeft + gutter_->width();
            float textX = gutterW + 8.0f;
            float viewH = fwh - tbH - sbH - findPanelH;
            float contentH = totalLines() * lineStep;
            float scrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
            float maxScroll = contentH + scrollPad > viewH ? contentH + scrollPad - viewH : 0.f;
            auto clampScroll = [&] { if (scrollY_ < 0.f) scrollY_ = 0.f; if (scrollY_ > maxScroll) scrollY_ = maxScroll; };
            if (!drawMinimap && mx >= sbX && mx < mmX && my >= tbH && my < fwh - sbH - findPanelH) {
                float thumbH = contentH > 0.f ? viewH * (viewH / contentH) : viewH;
                if (thumbH > viewH) thumbH = viewH;
                if (thumbH < 20.f) thumbH = 20.f;
                float thumbY = maxScroll > 0.f ? tbH + (scrollY_ / maxScroll) * (viewH - thumbH) : tbH;
                scrollbarDragging_ = true;
                scrollbarDragOffset_ = my >= thumbY && my <= thumbY + thumbH ? my - thumbY : thumbH / 2.f;
                float usable = viewH - thumbH;
                float rel = usable > 0.f ? (my - tbH - scrollbarDragOffset_) / usable : 0.f;
                scrollY_ = rel * maxScroll; clampScroll(); continue;
            }
            float editorLeft = activePaneLeft + gutter_->width() + 8.f;
            float editorRight = mmX - (!drawMinimap ? 10.f : 0.f);
            float editorW = editorRight - editorLeft;
            computeMaxLineWidth();
            float maxScrollX = (!wordWrap_ && editorW > 0.f) ? std::max(0.f, maxLineWidth_ - editorW) : 0.f;
            if (maxScrollX > 0.f && mx >= editorLeft && mx < editorRight && my >= fwh - sbH - findPanelH - 12.f && my < fwh - sbH - findPanelH) {
                float thumbW = std::max(20.f, editorW * (editorW / maxLineWidth_));
                if (thumbW > editorW) thumbW = editorW;
                float thumbX = editorLeft + (scrollX_ / maxScrollX) * (editorW - thumbW);
                horizontalScrollbarDragging_ = true;
                horizontalScrollbarDragOffset_ = mx >= thumbX && mx <= thumbX + thumbW ? mx - thumbX : thumbW / 2.f;
                float usable = editorW - thumbW;
                float rel = usable > 0.f ? (mx - editorLeft - horizontalScrollbarDragOffset_) / usable : 0.f;
                scrollX_ = rel * maxScrollX;
                if (scrollX_ < 0.f) scrollX_ = 0.f;
                if (scrollX_ > maxScrollX) scrollX_ = maxScrollX;
                continue;
            }
            if (drawMinimap && mx >= mmX && my >= tbH && my < fwh - sbH - findPanelH) {
                float minimapH = viewH;
                float vpH = minimapH * 0.15f;
                float vpTop = tbH + (maxScroll > 0.f ? (scrollY_ / maxScroll) * (minimapH - vpH) : 0.f);
                if (vpTop < tbH) vpTop = tbH;
                if (vpTop + vpH > fwh - sbH - findPanelH) vpTop = fwh - sbH - findPanelH - vpH;
                if (my >= vpTop && my <= vpTop + vpH) {
                    minimapDragging_ = true;
                    minimapPendingJump_ = false;
                    minimapDragStartY_ = my;
                    minimapDragStartScrollY_ = scrollY_;
                } else {
                    minimapPendingJump_ = true;
                    minimapPendingJumpY_ = my;
                }
                continue;
            }
            // status bar popup click
            if (statusPopup_ != StatusPopup::None) {
                int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
                float popW = 240.f, popH = itemCount * 24.f + 4.f;
                if (mx >= popupX_ && mx <= popupX_ + popW && my >= popupY_ && my <= popupY_ + popH) {
                    int idx = (int)std::floor((my - popupY_ - 2.f) / 24.f);
                    if (statusPopup_ == StatusPopup::Syntax) idx += popupScroll_;
                    if (idx >= 0 && idx < (statusPopup_ == StatusPopup::Indent ? 8 : syntaxLangCount)) {
                        if (statusPopup_ == StatusPopup::Indent) {
                            if (idx == 0) { useTabs_ = false; syntax_->setUseTabs(false); SettingsManager::instance().set("translate_tabs_to_spaces", true); SettingsManager::instance().save(); }
                            else if (idx == 1) { useTabs_ = true; syntax_->setUseTabs(true); SettingsManager::instance().set("translate_tabs_to_spaces", false); SettingsManager::instance().save(); }
                            else if (idx == 2) { tabSize_ = 2; syntax_->setTabSize(2); SettingsManager::instance().set("tab_size", 2); SettingsManager::instance().save(); }
                            else if (idx == 3) { tabSize_ = 4; syntax_->setTabSize(4); SettingsManager::instance().set("tab_size", 4); SettingsManager::instance().save(); }
                            else if (idx == 4) { tabSize_ = 8; syntax_->setTabSize(8); SettingsManager::instance().set("tab_size", 8); SettingsManager::instance().save(); }
                            else if (idx == 5) convertIndentation(true);
                            else if (idx == 6) convertIndentation(false);
                            else if (idx == 7) guessIndent();
                        } else {
                            if (idx < syntaxLangCount) {
                                if (std::string(syntaxLanguages[idx]) == "Automatic") {
                                    if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName.clear();
                                    detectSyntax();
                                } else {
                                    syntax_->setLanguageByName(syntaxLanguages[idx]);
                                    if (activeTab_ < tabs_.size()) tabs_[activeTab_].manualSyntaxName = syntaxLanguages[idx];
                                }
                                syntaxLangIndex_ = idx;
                                syntaxDirty_ = true; indentsDirty_ = true;
                                syntax_->parse(textBuffer);
                            }
                        }
                    }
                    statusPopup_ = StatusPopup::None;
                    continue;
                }
                statusPopup_ = StatusPopup::None;
                continue;
            }
            // status bar click
            if (my >= fwh - sbH && my < fwh) {
                float editorRight = fww;
                std::string indentLabel = useTabs_ ? ("Tab Size: " + std::to_string(tabSize_)) : ("Spaces: " + std::to_string(tabSize_));
                float indentW = fontAtlas().measureText(indentLabel);
                std::string synLabel = syntax_->languageName();
                float synW = fontAtlas().measureText(synLabel);
                float indentX = editorRight - indentW - synW - 32.f - 12.f;
                float synX = editorRight - synW - 12.f;
                if (mx >= indentX && mx <= indentX + indentW + 10.f) {
                    statusPopup_ = StatusPopup::Indent; popupX_ = indentX; popupY_ = fwh - sbH - 8 * 24.f - 4.f; popupSelected_ = 0; popupScroll_ = 0; popupX_ = std::max(0.f, std::min(popupX_, (float)fww - statusPopupWidth() - 2.f)); continue;
                }
                if (mx >= synX && mx <= synX + synW + 10.f) {
                    int visibleLangs = std::min(syntaxLangCount, 18);
                    statusPopup_ = StatusPopup::Syntax; popupX_ = synX; popupY_ = fwh - sbH - visibleLangs * 24.f - 4.f; popupSelected_ = 0; popupScroll_ = 0; popupX_ = std::max(0.f, std::min(popupX_, (float)fww - statusPopupWidth() - 2.f)); continue;
                }
            }
            // find/replace button clicks
            if (find_.active && find_.replaceActive) {
                float barH = 64.f, barY = fwh - sbH - barH;
                float er = fww - ((minimapVisible_) ? 100.f : 0.f) - 10.f;
                float bx = er - 280.f;
                if (my >= barY + 26.f && my <= barY + 44.f) {
                    if (mx >= bx && mx <= bx + 72.f) { doReplace(); continue; }
                    if (mx >= bx + 80.f && mx <= bx + 170.f) { doReplaceAll(); continue; }
                }
            }
            // gutter fold click
            if (my > tbH && mx < gutterW) {
                float clickY = my + scrollY_ - textOriginY;
                size_t clickLine = clickY > 0.f ? (size_t)std::floor(clickY / lineStep) : 0;
                if (clickLine < totalLines()) {
                    computeLineIndents();
                    if (isFoldableLine(clickLine) || isFoldStart(clickLine)) { toggleFold(clickLine); continue; }
                }
            }
            if (my > tbH && mx >= gutterW) {
                if (activeTab_ < tabs_.size() && tabs_[activeTab_].preview) { tabs_[activeTab_].preview = false; saveSession(); }
                auto mod = SDL_GetModState();
                float clickY = my + scrollY_ - textOriginY;
                size_t clickLine = clickY > 0.f ? (size_t)std::floor(clickY / lineStep) : 0;
                if (clickLine >= totalLines()) clickLine = totalLines() - 1;
                size_t ls = lineStartForLine(clickLine), le = lineEnd(ls);
                std::string_view lt(textBuffer.data() + ls, le - ls);
                size_t col = byteOffsetForRenderedX(fontAtlas(), lt, mx - textX + scrollX_);
                size_t clickPos = ls + col;
                if (e.button.clicks == 1 && !(mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT)) && selections_.size() == 1 && selections_[0].hasSelection() &&
                    clickPos > selections_[0].min() && clickPos < selections_[0].max() && !binaryView_) {
                    dragTextPending_ = true; dragTextActive_ = false;
                    dragSelA_ = selections_[0].min(); dragSelB_ = selections_[0].max();
                    dragStartX_ = (int)mx; dragStartY_ = (int)my;
                    continue;
                }
                if (mod & KMOD_CTRL) { selections_.emplace_back(clickPos); }
                else if (mod & KMOD_ALT) {
                    boxSelActive_ = true;
                    int clickLine = (int)lineOfPos(clickPos);
                    boxSelStartLine_ = clickLine; boxSelStartCol_ = (int)col;
                    boxSelEndLine_ = clickLine; boxSelEndCol_ = (int)col;
                    selections_.clear(); selections_.emplace_back(clickPos);
                }
                else if (mod & KMOD_SHIFT) selections_[0].cursor = clickPos;
                else { selections_.clear(); selections_.emplace_back(clickPos); }
                if (e.button.clicks >= 2 && !(mod & (KMOD_CTRL | KMOD_ALT | KMOD_SHIFT)) && openFindResultAtCursor()) { selecting_ = false; continue; }
                clickUnit_ = 1;
                if (e.button.clicks >= 2 && !(mod & (KMOD_ALT | KMOD_SHIFT))) {
                    auto& s = selections_.back();
                    size_t a = clickPos, b = clickPos;
                    if (e.button.clicks == 2) {
                        auto wc = [](char c) { return std::isalnum((unsigned char)c) || c == '_'; };
                        while (a > ls && wc(textBuffer[a - 1])) --a;
                        while (b < le && wc(textBuffer[b])) ++b;
                        clickUnit_ = 2;
                    } else { a = ls; b = le < textBuffer.size() ? le + 1 : le; clickUnit_ = 3; }
                    s.anchor = a; s.cursor = b;
                    clickLo_ = a; clickHi_ = b;
                }
                selecting_ = true;
                acActive_ = false;
                desiredCursorX_ = -1.f;
            }
        }
        else if (e.type == SDL_MOUSEBUTTONUP && e.button.button == 1) {
            if (minimapPendingJump_) {
                int rw = 0, rh = 0; SDL_GetWindowSize(window_, &rw, &rh);
                float tbH = titlebar_->height() + tabBarH_;
                float sbH = statusbar_->height();
                float viewH = (float)rh - tbH - sbH;
                float lineStep = fontAtlas().lineHeight();
                float contentH = totalLines() * lineStep;
                float scrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
                float maxScroll = contentH + scrollPad > viewH ? contentH + scrollPad - viewH : 0.f;
                float rel = viewH > 0.f ? (minimapPendingJumpY_ - tbH) / viewH : 0.f;
                if (rel < 0.f) rel = 0.f;
                if (rel > 1.f) rel = 1.f;
                scrollY_ = rel * maxScroll;
            }
            if (dragTextPending_) {
                size_t pos = textPosAtMouse((float)e.button.x, (float)e.button.y);
                size_t a = dragSelA_, b = dragSelB_;
                bool copy = (SDL_GetModState() & KMOD_CTRL) != 0;
                dragTextPending_ = false;
                if (dragTextActive_ && (pos < a || pos > b) && b <= textBuffer.size()) {
                    std::string moved = textBuffer.substr(a, b - a);
                    pushUndo();
                    size_t np = pos;
                    if (!copy) {
                        selections_.clear(); selections_.emplace_back(a, b);
                        deleteSelection();
                        if (pos > b) np = pos - (b - a);
                    }
                    selections_.clear(); selections_.emplace_back(np);
                    insertText(moved);
                    selections_[0].anchor = np; selections_[0].cursor = np + moved.size();
                    ensureCursorVisible();
                } else {
                    selections_.clear(); selections_.emplace_back(pos);
                }
                dragTextActive_ = false;
                continue;
            }
            selecting_ = false;
            boxSelActive_ = false;
            minimapDragging_ = false;
            minimapPendingJump_ = false;
            scrollbarDragging_ = false;
            horizontalScrollbarDragging_ = false;
        }
        else if (e.type == SDL_KEYDOWN) {
            auto mod = e.key.keysym.mod; auto sym = e.key.keysym.sym;
            if (sym == SDLK_LCTRL || sym == SDLK_RCTRL || sym == SDLK_LSHIFT || sym == SDLK_RSHIFT ||
                sym == SDLK_LALT || sym == SDLK_RALT || sym == SDLK_LGUI || sym == SDLK_RGUI) {
                continue;
            }
            auto& sel = selections_[0];
            bool shift = mod & KMOD_SHIFT, ctrl = mod & KMOD_CTRL;
            // convert to key string for keybinding dispatch
            {
                std::string keyStr;
                if (ctrl) keyStr += "ctrl+";
                if (mod & KMOD_ALT) keyStr += "alt+";
                if (shift && !ctrl) keyStr += "shift+";
                if (ctrl && shift) keyStr += "shift+";
                if (sym >= SDLK_a && sym <= SDLK_z) keyStr += (char)(sym);
                else if (sym >= SDLK_0 && sym <= SDLK_9) keyStr += (char)(sym);
                else if (sym >= SDLK_F1 && sym <= SDLK_F12) keyStr += "f" + std::to_string(sym - SDLK_F1 + 1);
                else if (sym == SDLK_SLASH) keyStr += "/";
                else if (sym == SDLK_BACKSLASH) keyStr += "\\";
                else if (sym == SDLK_SPACE) keyStr += "space";
                else if (sym == SDLK_RETURN) keyStr += "enter";
                else if (sym == SDLK_TAB) keyStr += "tab";
                else if (sym == SDLK_BACKSPACE) keyStr += "backspace";
                else if (sym == SDLK_UP) keyStr += "up";
                else if (sym == SDLK_DOWN) keyStr += "down";
                else if (sym == SDLK_LEFT) keyStr += "left";
                else if (sym == SDLK_RIGHT) keyStr += "right";
                else if (sym == SDLK_HOME) keyStr += "home";
                else if (sym == SDLK_END) keyStr += "end";
                else if (sym == SDLK_PAGEUP) keyStr += "pageup";
                else if (sym == SDLK_PAGEDOWN) keyStr += "pagedown";
                else if (sym == SDLK_INSERT) keyStr += "insert";
                else if (sym == SDLK_DELETE) keyStr += "delete";
                else if (sym == SDLK_BACKQUOTE) keyStr += "`";
                else if (sym == SDLK_MINUS) keyStr += "-";
                else if (sym == SDLK_EQUALS) keyStr += "=";
                else if (sym == SDLK_LEFTBRACKET) keyStr += "[";
                else if (sym == SDLK_RIGHTBRACKET) keyStr += "]";
                else if (sym == SDLK_SEMICOLON) keyStr += ";";
                else if (sym == SDLK_QUOTE) keyStr += "'";
                else if (sym == SDLK_COMMA) keyStr += ",";
                else if (sym == SDLK_PERIOD) keyStr += ".";
                if (!keyStr.empty()) {
                    // try chord dispatch
                    if (pendingCtrlK_) {
                        pendingCtrlK_ = false;
                        if (KeyBindingManager::instance().dispatchChord("ctrl+k", keyStr)) continue;
                    }
                    if (!pendingChordKey_.empty()) {
                        std::string first = pendingChordKey_;
                        pendingChordKey_.clear();
                        if (KeyBindingManager::instance().dispatchChord(first, keyStr)) continue;
                    }
                    if (KeyBindingManager::instance().dispatch(keyStr)) continue;
                    // check if this starts a chord
                    if (keyStr != "ctrl+k" && KeyBindingManager::instance().hasChord(keyStr)) { pendingCtrlK_ = false; pendingChordKey_ = keyStr; continue; }
                }
            }
            if (pendingCtrlK_) {
                pendingCtrlK_ = false;
                if (ctrl && sym == SDLK_b) { toggleSidebar(); continue; }
                if (ctrl && sym == SDLK_z) { if (shift) revertAllModifications(); else revertHunk(); continue; }
                if (ctrl && sym == SDLK_v) { openPasteHistory(); continue; }
                if (ctrl && sym == SDLK_t) { foldTagAttributes(); continue; }
                if (ctrl && sym == SDLK_RIGHTBRACKET) { reindent(); continue; }
                if (sym == SDLK_LEFT || sym == SDLK_RIGHT) { if (shift) moveFileToNeighboringGroup(sym == SDLK_RIGHT); else focusNeighboringGroup(sym == SDLK_RIGHT); continue; }
                if (sym == SDLK_UP) { newGroup(); continue; }
                if (sym == SDLK_DOWN) { closeGroup(); continue; }
                if (ctrl && sym == SDLK_1) { foldByLevel(1); continue; }
                if (ctrl && sym == SDLK_2) { foldByLevel(2); continue; }
                if (ctrl && sym == SDLK_3) { foldByLevel(3); continue; }
                if (ctrl && sym == SDLK_0) { unfoldAll(); continue; }
                if (ctrl && sym == SDLK_d) { quickSkipNext(); continue; }
                if (ctrl && sym == SDLK_SPACE) { setMark(); continue; }
                if (ctrl && sym == SDLK_a) { selectToMark(); continue; }
                if (ctrl && sym == SDLK_w) { deleteToMark(); continue; }
                if (ctrl && sym == SDLK_x) { swapWithMark(); continue; }
                if (ctrl && sym == SDLK_y) { yank(); continue; }
                if (ctrl && sym == SDLK_c) { showAtCenter(); continue; }
                if (ctrl && sym == SDLK_j) { unfoldAll(); continue; }
                if (ctrl && sym == SDLK_k) { deleteToLineEnd(); continue; }
                if (ctrl && sym == SDLK_BACKSPACE) { deleteToLineStart(); continue; }
                if (ctrl && sym == SDLK_u) { convertCaseUpper(); continue; }
                if (ctrl && sym == SDLK_l) { convertCaseLower(); continue; }
            }
            if (ctrl && sym == SDLK_q) running_ = false;
            else if (sym == SDLK_ESCAPE) { snippetActive_ = false; autoScrollActive_ = false; if (consoleOpen_) { consoleOpen_ = false; } else { selections_.clear(); selections_.emplace_back(sel.cursor); find_.active = false; goto_.active = false; commandPalette_.active = false; if (pluginInputPanel_.active) finishPluginInputPanel(false); if (pluginQuickPanel_.active) finishPluginQuickPanel(-1); tabDropdownOpen_ = false; acActive_ = false; } }
            else if (ctrl && sym == SDLK_k) { pendingCtrlK_ = true; }
            else if (ctrl && shift && sym == SDLK_UP) { swapLineUp(); }
            else if (ctrl && shift && sym == SDLK_DOWN) { swapLineDown(); }
            else if (ctrl && (mod & KMOD_ALT) && sym == SDLK_UP) {
                int curLine = (int)lineOfPos(selections_[0].cursor);
                if (curLine > 0) {
                    size_t ls = lineStartForLine(curLine - 1);
                    size_t col = std::min(selections_[0].cursor - lineStart(selections_[0].cursor), lineEnd(ls) - ls);
                    selections_.insert(selections_.begin(), SelRange(ls + col));
                }
            }
            else if (ctrl && (mod & KMOD_ALT) && sym == SDLK_DOWN) {
                int curLine = (int)lineOfPos(selections_[0].cursor);
                if (curLine < (int)totalLines() - 1) {
                    size_t ls = lineStartForLine(curLine + 1);
                    size_t col = std::min(selections_[0].cursor - lineStart(selections_[0].cursor), lineEnd(ls) - ls);
                    selections_.emplace_back(ls + col);
                }
            }
            else if (ctrl && shift && sym == SDLK_d) { duplicateLine(); }
            else if (ctrl && shift && sym == SDLK_k) { deleteLine(); }
            else if (ctrl && shift && sym == SDLK_j) { joinLines(); }
            else if (ctrl && !shift && sym == SDLK_SLASH) { toggleLineComment(); }
            else if (ctrl && shift && sym == SDLK_SLASH) { toggleBlockComment(); }
            else if (ctrl && sym == SDLK_a) { sel.anchor = 0; sel.cursor = textBuffer.size(); }
            else if (ctrl && sym == SDLK_c) copySelectionOrLine();
            else if (ctrl && sym == SDLK_x) cutSelectionOrLine();
            else if (ctrl && sym == SDLK_v) pasteClipboard(shift);
            else if (ctrl && sym == SDLK_z) { if (shift) doRedo(); else doUndo(); }
            else if (ctrl && sym == SDLK_y) doRedo();
            else if (ctrl && !shift && sym == SDLK_f) { findPanelIsInFiles_ = false; find_.active = true; find_.replaceActive = false; find_.query.clear(); find_.matches.clear(); findFocus_ = 0; findEditorFocus_ = false; }
            else if (ctrl && sym == SDLK_BACKQUOTE) { consoleOpen_ = !consoleOpen_; }
            else if (ctrl && !shift && sym == SDLK_h) { findPanelIsInFiles_ = false; find_.active = true; find_.replaceActive = true; find_.query.clear(); find_.matches.clear(); findFocus_ = 0; findEditorFocus_ = false; }
            else if (ctrl && sym == SDLK_s) { if (shift) saveFileAs(); else saveFile(); }
            else if (ctrl && shift && sym == SDLK_t) reopenClosedTab();
            else if (ctrl && shift && sym == SDLK_p) commandPalette();
            else if (ctrl && sym == SDLK_p) { goto_.active = true; goto_.query.clear(); goto_.selected = 0; goto_.items.clear(); }
            else if (ctrl && sym == SDLK_o) openFileDialog();
            else if (ctrl && sym == SDLK_F2) { toggleBookmark(); }
            else if (ctrl && shift && sym == SDLK_F2) { clearBookmarks(); }
            else if (sym == SDLK_F2 && (mod & KMOD_ALT)) { selectAllBookmarks(); }
            else if (sym == SDLK_F2 && (mod & KMOD_SHIFT)) { prevBookmark(); }
            else if (sym == SDLK_F2 && !(mod & KMOD_CTRL)) { nextBookmark(); }
            else if (sym == SDLK_F11 && !(mod & KMOD_SHIFT)) { toggleFullscreen(); }
            else if ((mod & KMOD_ALT) && sym == SDLK_z) { wordWrap_ = !wordWrap_; visualLines_.clear(); }
            else if (ctrl && !shift && sym == SDLK_n) newBuffer();
            else if (ctrl && !shift && sym == SDLK_w) closeTab(activeTab_);
            else if (ctrl && shift && sym == SDLK_LEFTBRACKET) toggleFold(lineOfPos(sel.cursor));
            else if (ctrl && shift && sym == SDLK_RIGHTBRACKET) {
                size_t line = lineOfPos(sel.cursor);
                int ln = static_cast<int>(line);
                for (auto it = foldedRegions_.begin(); it != foldedRegions_.end(); ++it) {
                    if (it->first == ln || (ln > it->first && ln <= it->second)) { foldedRegions_.erase(it); break; }
                }
            }
            else if (handleCommandShortcut(sym, mod)) {}
            else if (sym == SDLK_BACKSPACE) {
                pushUndo();
                if (sel.hasSelection()) deleteSelection();
                else if (sel.cursor > 0) {
                    size_t pos = sel.cursor; auto it = textBuffer.begin() + pos; --it;
                    while (it != textBuffer.begin() && (*it & 0xC0) == 0x80) --it;
                    size_t ds = it - textBuffer.begin();
                    if (!useTabs_ && tabSize_ > 1 && textBuffer[ds] == ' ') {   // inside leading spaces, back up to the previous tab stop
                        size_t ls = lineStart(pos), col = pos - ls;
                        bool leading = true;
                        for (size_t i = ls; i < pos; ++i) if (textBuffer[i] != ' ') { leading = false; break; }
                        size_t step = col % (size_t)tabSize_;
                        if (leading && col > 1) { if (step == 0) step = (size_t)tabSize_; ds = pos - std::min(step, col); }
                    }
                    // auto-pair backspace
                    if (autoPair_ && pos < textBuffer.size()) {
                        char prev = textBuffer[ds], next = textBuffer[pos];
                        if ((prev=='('&&next==')')||(prev=='['&&next==']')||(prev=='{'&&next=='}')||(prev=='"'&&next=='"')||(prev=='\''&&next=='\'')) {
                            textBuffer.erase(ds, 2); invalidateLineIndex();
                            sel.anchor = sel.cursor = ds; dirty_ = true; desiredCursorX_ = -1.f;
                            goto did_backspace;
                        }
                    }
                    textBuffer.erase(ds, pos - ds); invalidateLineIndex();
                    sel.anchor = sel.cursor = ds; dirty_ = true; desiredCursorX_ = -1.f;
                }
                did_backspace:;
            }
            else if (sym == SDLK_DELETE) {
                pushUndo();
                if (sel.hasSelection()) deleteSelection();
                else if (sel.cursor < textBuffer.size()) {
                    size_t pos = sel.cursor, de = pos + 1;
                    while (de < textBuffer.size() && (textBuffer[de] & 0xC0) == 0x80) ++de;
                    textBuffer.erase(pos, de - pos); invalidateLineIndex(); dirty_ = true;
                }
            }
            else if (sym == SDLK_RETURN) {
                if (acActive_) acceptAutocomplete();
                else if (openFindResultAtCursor()) {}
                else if (sendPluginViewTextCommand("insert", "\n")) {}
                else insertNewline();
            }
            else if (sym == SDLK_TAB) {
                if (acActive_) { acceptAutocomplete(); }
                else if (snippetActive_ && advanceSnippet(!shift)) {}
                else if (!shift && expandSnippetTrigger()) {}
                else pressTab(shift);
            }
            else if (sym == SDLK_LEFT) {
                if (ctrl || (mod & KMOD_ALT)) {
                    size_t pos = (mod & KMOD_ALT) && !ctrl ? subwordLeft(textBuffer, sel.cursor) : textWordLeft(textBuffer, sel.cursor);
                    if (shift) sel.cursor = pos; else sel.anchor = sel.cursor = pos;
                } else if (!shift && sel.hasSelection()) { sel.anchor = sel.cursor = sel.min(); desiredCursorX_ = -1.f; }
                else { if (sel.cursor > 0) { size_t p = prevUtf8(textBuffer, sel.cursor); if (shift) sel.cursor = p; else sel.anchor = sel.cursor = p; } desiredCursorX_ = -1.f; }
            }
            else if (sym == SDLK_RIGHT) {
                if (ctrl || (mod & KMOD_ALT)) {
                    size_t pos = (mod & KMOD_ALT) && !ctrl ? subwordRight(textBuffer, sel.cursor) : textWordRight(textBuffer, sel.cursor);
                    if (shift) sel.cursor = pos; else sel.anchor = sel.cursor = pos;
                } else if (!shift && sel.hasSelection()) { sel.anchor = sel.cursor = sel.max(); desiredCursorX_ = -1.f; }
                else { if (sel.cursor < textBuffer.size()) { size_t p = nextUtf8Boundary(textBuffer, sel.cursor); if (shift) sel.cursor = p; else sel.anchor = sel.cursor = p; } desiredCursorX_ = -1.f; }
            }
            else if (sym == SDLK_INSERT && !ctrl && !shift) { overwrite_ = !overwrite_; }
            else if (sym == SDLK_UP) {
                if (acActive_) { if (acSelected_ > 0) --acSelected_; }
                else if (moveToLimit_ && lineOfPos(sel.cursor) == 0) { if (shift) sel.cursor = 0; else sel.anchor = sel.cursor = 0; }
                else { size_t cl = lineOfPos(sel.cursor); if (cl > 0) {
                    size_t ls = lineStartForLine(cl - 1), le = lineEnd(ls);
                    std::string_view lt(textBuffer.data() + ls, le - ls);
                    if (desiredCursorX_ < 0) desiredCursorX_ = fontAtlas().measureText(textBuffer.substr(lineStart(sel.cursor), sel.cursor - lineStart(sel.cursor)));
                    size_t col = 0; float adv = 0;
                    for (size_t i = 0; i < lt.size(); ) {
                        uint32_t cp = (uint8_t)lt[i]; int b = 1;
                        if (cp >= 0xF0) b = 4; else if (cp >= 0xE0) b = 3; else if (cp >= 0xC0) b = 2;
                        int cw = (cp == '\t') ? (int)fontAtlas().measureText(" ") * 2 : fontAtlas().getGlyph(cp).advance;
                        if (adv + cw / 2.f > desiredCursorX_) break; adv += cw; col += b; i += b;
                    }
                    size_t np = ls + col; if (shift) sel.cursor = np; else sel.anchor = sel.cursor = np;
                } }
            }
            else if (sym == SDLK_DOWN) {
                if (acActive_) { if (acSelected_ < (int)acItems_.size() - 1) ++acSelected_; }
                else if (moveToLimit_ && lineOfPos(sel.cursor) + 1 >= totalLines()) { size_t end = textBuffer.size(); if (shift) sel.cursor = end; else sel.anchor = sel.cursor = end; }
                else { size_t cl = lineOfPos(sel.cursor); if (cl < totalLines() - 1) {
                    size_t nls = lineStartForLine(cl + 1), le = lineEnd(nls);
                    std::string_view lt(textBuffer.data() + nls, le - nls);
                    if (desiredCursorX_ < 0) desiredCursorX_ = fontAtlas().measureText(textBuffer.substr(lineStart(sel.cursor), sel.cursor - lineStart(sel.cursor)));
                    size_t col = 0; float adv = 0;
                    for (size_t i = 0; i < lt.size(); ) {
                        uint32_t cp = (uint8_t)lt[i]; int b = 1;
                        if (cp >= 0xF0) b = 4; else if (cp >= 0xE0) b = 3; else if (cp >= 0xC0) b = 2;
                        int cw = (cp == '\t') ? (int)fontAtlas().measureText(" ") * 2 : fontAtlas().getGlyph(cp).advance;
                        if (adv + cw / 2.f > desiredCursorX_) break; adv += cw; col += b; i += b;
                    }
                    size_t np = nls + col; if (shift) sel.cursor = np; else sel.anchor = sel.cursor = np;
                } }
            }
            else if (sym == SDLK_HOME) {
                if (ctrl) { if (shift) sel.cursor = 0; else sel.anchor = sel.cursor = 0; }
                else {
                    size_t ls = lineStart(sel.cursor), firstText = ls;
                    while (firstText < textBuffer.size() && (textBuffer[firstText] == ' ' || textBuffer[firstText] == '\t')) ++firstText;
                    if (firstText > lineEnd(ls)) firstText = lineEnd(ls);
                    size_t target = sel.cursor == firstText ? ls : firstText;
                    if (shift) sel.cursor = target; else sel.anchor = sel.cursor = target;
                }
                desiredCursorX_ = -1.f;
            }
            else if (sym == SDLK_END) {
                if (ctrl) { if (shift) sel.cursor = textBuffer.size(); else sel.anchor = sel.cursor = textBuffer.size(); }
                else { size_t le = lineEnd(sel.cursor); if (shift) sel.cursor = le; else sel.anchor = sel.cursor = le; }
                desiredCursorX_ = -1.f;
            }
            else if (sym == SDLK_PAGEUP) {
                int w1, h1; SDL_GetWindowSize(window_, &w1, &h1);
                float vl = (h1 - titlebar_->height() - tabBarH_ - statusbar_->height()) / fontAtlas().lineHeight();
                size_t cl = lineOfPos(sel.cursor), tl = (cl > (size_t)vl) ? cl - (size_t)vl : 0;
                size_t p = lineStartForLine(tl); if (shift) sel.cursor = p; else sel.anchor = sel.cursor = p; desiredCursorX_ = -1.f;
            }
            else if (sym == SDLK_PAGEDOWN) {
                int w1, h1; SDL_GetWindowSize(window_, &w1, &h1);
                float vl = (h1 - titlebar_->height() - tabBarH_ - statusbar_->height()) / fontAtlas().lineHeight();
                size_t cl = lineOfPos(sel.cursor), tl = cl + (size_t)vl, tot = totalLines();
                if (tl >= tot) tl = tot - 1;
                size_t p = lineStartForLine(tl); if (shift) sel.cursor = p; else sel.anchor = sel.cursor = p; desiredCursorX_ = -1.f;
            }
            if (dirty_) { syntaxDirty_ = true; indentsDirty_ = true; maxLineWidthDirty_ = true; }
            ensureCursorVisible();
        }
        else if (e.type == SDL_TEXTINPUT) {
            if (overwrite_ && !binaryView_ && selections_.size() == 1 && !selections_[0].hasSelection() &&
                selections_[0].cursor < textBuffer.size() && textBuffer[selections_[0].cursor] != '\n' && textBuffer[selections_[0].cursor] != '\r') {
                pushUndo();
                selections_[0].anchor = selections_[0].cursor;
                selections_[0].cursor = nextUtf8Boundary(textBuffer, selections_[0].cursor);
                deleteSelection();
            }
            handleAutoPair(e.text.text);
        }
    }
}

void Application::pollConsoleLog() {
    try {
        fs::path logPath = fs::path(paths_.localDir) / "Console.log";
        if (!fs::exists(logPath)) return;
        uintmax_t size = fs::file_size(logPath);
        if (size < consoleLogReadPos_) consoleLogReadPos_ = 0;
        if (size == consoleLogReadPos_) return;
        std::ifstream f(logPath, std::ios::binary);
        if (!f) return;
        f.seekg((std::streamoff)consoleLogReadPos_);
        std::ostringstream ss;
        ss << f.rdbuf();
        consoleBuffer_ += ss.str();
        consoleLogReadPos_ = (size_t)size;
        constexpr size_t maxConsoleBytes = 256 * 1024;
        if (consoleBuffer_.size() > maxConsoleBytes) {
            size_t eraseTo = consoleBuffer_.size() - maxConsoleBytes;
            size_t nl = consoleBuffer_.find('\n', eraseTo);
            consoleBuffer_.erase(0, nl == std::string::npos ? eraseTo : nl + 1);
        }
    } catch (...) {}
}

void Application::toggleConsole() {
    consoleOpen_ = !consoleOpen_;
    if (consoleOpen_) pollConsoleLog();
}

void Application::pollPluginBridge() {
    if (pluginQuickPanel_.active || pluginInputPanel_.active) return;
    try {
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        if (!fs::exists(bridge)) return;
        fs::path chosen;
        fs::file_time_type chosenTime{};
        for (auto& entry : fs::directory_iterator(bridge)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
            std::string path = entry.path().string();
            if (path.find(".request.json") == std::string::npos || handledPluginRequests_.count(path)) continue;
            auto t = fs::last_write_time(entry.path());
            if (chosen.empty() || t < chosenTime) { chosen = entry.path(); chosenTime = t; }
        }
        if (chosen.empty()) return;
        std::ifstream f(chosen, std::ios::binary);
        if (!f) return;
        nlohmann::json j; f >> j;
        std::string type = j.value("type", "");
        // One-shot requests are deleted once handled so a chatty plugin does not fill the bridge folder.
        if (type == "status_message" || type == "completions" || type == "view_phantoms" || type == "view_popup" ||
            type == "view_regions" || type == "open_file" || type == "view_goto") {
            f.close();
            std::error_code rmError;
            fs::remove(chosen, rmError);
        }
        if (type == "status_message") {
            pluginStatusText_ = j.value("text", "");
            pluginStatusUntil_ = SDL_GetTicks() + 5000;
            handledPluginRequests_.insert(chosen.string());
            return;
        }
        if (type == "open_file" || type == "view_goto") {   // a plugin opens a real file and/or moves the caret (go to definition)
            handledPluginRequests_.insert(chosen.string());
            applyPluginGoto(j, type == "open_file");
            return;
        }
        if (type == "dialog" || type == "file_dialog" || type == "clipboard_get" || type == "clipboard_set") {
            handledPluginRequests_.insert(chosen.string());
            handlePluginRpc(type, j);
            return;
        }
        if (type == "completions") {
            handledPluginRequests_.insert(chosen.string());
            applyPluginCompletions(j);
            return;
        }
        if (type == "view_phantoms") {
            handledPluginRequests_.insert(chosen.string());
            applyPluginPhantoms(j);
            return;
        }
        if (type == "view_popup") {
            handledPluginRequests_.insert(chosen.string());
            applyPluginPopup(j);
            return;
        }
        if (type == "view_regions") {
            handledPluginRequests_.insert(chosen.string());
            applyPluginRegions(j);
            return;
        }
        if (type == "view_edit") {
            handledPluginRequests_.insert(chosen.string());
            applyPluginViewEdit(j);
            return;
        }
        if (type == "view_update") {
            int id = j.value("id", 0);
            if (closedPluginViewIds_.count(id)) {
                handledPluginRequests_.insert(chosen.string());
                return;
            }
            std::string marker = "plugin://view/" + std::to_string(id);
            std::string name = j.value("name", "RC Chat");
            std::string content = j.value("content", "");
            bool focus = j.value("focus", true);
            bool rcChatView = false;
            std::string pluginSyntax;
            std::string pluginColorScheme;
            if (j.contains("settings") && j["settings"].is_object()) {
                rcChatView = j["settings"].value("rc_chat_view", false);
                pluginSyntax = j["settings"].value("syntax", "");
                pluginColorScheme = j["settings"].value("color_scheme", "");
            }
            if (rcChatView && (name.empty() || name == "untitled") && content == "> ") {
                handledPluginRequests_.insert(chosen.string());
                return;
            }
            size_t tabIndex = tabs_.size();
            for (size_t i = 0; i < tabs_.size(); ++i) {
                if (tabs_[i].filePath == marker) { tabIndex = i; break; }
            }
            std::string displayName = name.empty() ? "RC Chat" : name;
            if (tabIndex != tabs_.size() && rcChatView && displayName == "RC Chat" &&
                !tabs_[tabIndex].fileName.empty() && tabs_[tabIndex].fileName != "untitled") {
                displayName = tabs_[tabIndex].fileName;
            }
            if (tabIndex == tabs_.size()) {
                saveCurrentTab();
                TabBuffer tab;
                tab.filePath = marker;
                tab.fileName = displayName;
                tab.text = content;
                tab.dirty = false;
                tab.pluginOwned = true;
                tab.pluginSyntax = pluginSyntax;
                tab.pluginColorScheme = pluginColorScheme;
                tab.selections.emplace_back(content.size());
                tabs_.push_back(std::move(tab));
                tabIndex = tabs_.size() - 1;
            } else {
                tabs_[tabIndex].fileName = displayName;
                tabs_[tabIndex].text = content;
                tabs_[tabIndex].dirty = false;
                if (!pluginSyntax.empty()) tabs_[tabIndex].pluginSyntax = pluginSyntax;
                if (!pluginColorScheme.empty()) tabs_[tabIndex].pluginColorScheme = pluginColorScheme;
                tabs_[tabIndex].selections.clear();
                tabs_[tabIndex].selections.emplace_back(content.size());
            }
            if (focus) {
                if (tabIndex == activeTab_) loadTab(tabIndex);
                else switchToTab(tabIndex);
                if (rcChatView) {
                    ensureCursorVisible();
                    if (activeTab_ < tabs_.size()) tabs_[activeTab_].scrollY = scrollY_;
                }
            }
            else if (tabIndex == activeTab_) {
                loadTab(tabIndex);
                if (rcChatView) {
                    ensureCursorVisible();
                    if (activeTab_ < tabs_.size()) tabs_[activeTab_].scrollY = scrollY_;
                }
            }
            consoleBuffer_ += "[plugin-view] " + displayName + "\n";
            handledPluginRequests_.insert(chosen.string());
            return;
        }
        if (type == "input_panel") {
            pendingPluginCommand_.clear();
            pendingPluginCommandTicks_ = 0;
            pluginInputPanel_.requestPath = chosen.string();
            pluginInputPanel_.responsePath = j.value("response", "");
            pluginInputPanel_.caption = j.value("caption", "");
            pluginInputPanel_.text = j.value("initial_text", "");
            pluginInputPanel_.cur = pluginInputPanel_.anc = pluginInputPanel_.text.size();
            pluginInputPanel_.submitted = false;
            pluginInputPanel_.active = !pluginInputPanel_.responsePath.empty();
            if (pluginInputPanel_.active) {
                consoleBuffer_ += "[plugin-input-panel] " + pluginInputPanel_.caption + "\n";
                hidePopupWindow();
            }
            handledPluginRequests_.insert(chosen.string());
            return;
        }
        if (type != "quick_panel") { handledPluginRequests_.insert(chosen.string()); return; }
        pendingPluginCommand_.clear();
        pendingPluginCommandTicks_ = 0;
        pluginQuickPanel_.items.clear();
        pluginQuickPanel_.details.clear();
        pluginQuickPanel_.annotations.clear();
        pluginQuickPanel_.linkTexts.clear();
        pluginQuickPanel_.linkUrls.clear();
        for (auto& item : j["items"]) {
            if (item.is_object()) {
                pluginQuickPanel_.items.push_back(item.value("title", ""));
                pluginQuickPanel_.details.push_back(item.value("details", std::vector<std::string>{}));
                pluginQuickPanel_.annotations.push_back(item.value("annotation", ""));
                pluginQuickPanel_.linkTexts.push_back(item.value("link_text", ""));
                pluginQuickPanel_.linkUrls.push_back(item.value("link_url", ""));
            } else {
                pluginQuickPanel_.items.push_back(item.get<std::string>());
                pluginQuickPanel_.details.emplace_back();
                pluginQuickPanel_.annotations.emplace_back();
                pluginQuickPanel_.linkTexts.emplace_back();
                pluginQuickPanel_.linkUrls.emplace_back();
            }
        }
        pluginQuickPanel_.requestPath = chosen.string();
        pluginQuickPanel_.responsePath = j.value("response", "");
        pluginQuickPanel_.rich = j.value("rich", false);
        pluginQuickPanel_.query.clear();
        updatePluginQuickPanelResults(pluginQuickPanel_);
        pluginQuickPanel_.submitted = false;
        pluginQuickPanel_.active = !pluginQuickPanel_.items.empty() && !pluginQuickPanel_.responsePath.empty();
        if (pluginQuickPanel_.active) {
            consoleBuffer_ += "[plugin-quick-panel] " + std::to_string(pluginQuickPanel_.items.size()) + " items\n";
            hidePopupWindow();
        }
        handledPluginRequests_.insert(chosen.string());
    } catch (...) {}
}

void Application::finishPluginQuickPanel(int index) {
    if (!pluginQuickPanel_.active) return;
    if (pluginQuickPanel_.submitted) return;
    pluginQuickPanel_.submitted = true;
    std::string responsePath = pluginQuickPanel_.responsePath;
    pluginQuickPanel_.active = false;
    hidePopupWindow();
    try {
        nlohmann::json j;
        j["index"] = index;
        fs::path response = responsePath;
        fs::create_directories(response.parent_path());
        std::ofstream f(response, std::ios::binary | std::ios::trunc);
        f << j.dump();
        f.close();
        consoleBuffer_ += "[plugin-quick-panel] selected " + std::to_string(index) + "\n";
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        if (fs::exists(bridge)) {
            for (auto& entry : fs::directory_iterator(bridge)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                std::string path = entry.path().string();
                if (path.find(".request.json") == std::string::npos) continue;
                if (handledPluginRequests_.count(path)) continue;
                try {
                    std::ifstream requestFile(entry.path(), std::ios::binary);
                    nlohmann::json requestJson;
                    requestFile >> requestJson;
                    if (requestJson.value("type", "") == "quick_panel") handledPluginRequests_.insert(path);
                } catch (...) {}
            }
        }
    } catch (...) {}
    pluginQuickPanel_ = {};
}

void Application::finishPluginInputPanel(bool accepted) {
    if (!pluginInputPanel_.active) return;
    if (pluginInputPanel_.submitted) return;
    pluginInputPanel_.submitted = true;
    std::string responsePath = pluginInputPanel_.responsePath;
    std::string text = pluginInputPanel_.text;
    pluginInputPanel_.active = false;
    hidePopupWindow();
    try {
        nlohmann::json j;
        j["accepted"] = accepted;
        j["text"] = accepted ? text : "";
        fs::path response = responsePath;
        fs::create_directories(response.parent_path());
        std::ofstream f(response, std::ios::binary | std::ios::trunc);
        f << j.dump();
        f.close();
        consoleBuffer_ += accepted ? "[plugin-input-panel] accepted\n" : "[plugin-input-panel] canceled\n";
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        if (fs::exists(bridge)) {
            for (auto& entry : fs::directory_iterator(bridge)) {
                if (!entry.is_regular_file() || entry.path().extension() != ".json") continue;
                std::string path = entry.path().string();
                if (path.find(".request.json") == std::string::npos) continue;
                if (handledPluginRequests_.count(path)) continue;
                try {
                    std::ifstream requestFile(entry.path(), std::ios::binary);
                    nlohmann::json requestJson;
                    requestFile >> requestJson;
                    if (requestJson.value("type", "") == "input_panel") handledPluginRequests_.insert(path);
                } catch (...) {}
            }
        }
    } catch (...) {}
    pluginInputPanel_ = {};
}

bool Application::writePluginViewCommandRequest(const std::string& type, const std::string& commandName, const std::string& characters) {
    if (openFilePath_.rfind("plugin://view/", 0) != 0) return false;
    std::string idText = openFilePath_.substr(std::string("plugin://view/").size());
    int id = 0;
    try { id = std::stoi(idText); } catch (...) { return false; }
    try {
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        fs::create_directories(bridge);
        nlohmann::json j;
        j["type"] = type;
        j["id"] = id;
        j["command"] = commandName;
        j["args"] = nlohmann::json::object();
        if (type == "view_text_command") j["args"]["characters"] = characters;
        j["content"] = textBuffer;
        j["cursor"] = selections_.empty() ? textBuffer.size() : selections_[0].cursor;
        fs::path request = bridge / (std::to_string(SDL_GetTicks()) + "-" + std::to_string(id) + "-" + type + ".request.json");
        std::ofstream f(request, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump();
        consoleBuffer_ += "[" + type + "] " + commandName + "\n";
        return true;
    } catch (...) {
        return false;
    }
}

bool Application::sendPluginViewTextCommand(const std::string& commandName, const std::string& characters) {
    return writePluginViewCommandRequest("view_text_command", commandName, characters);
}

bool Application::sendPluginViewWindowCommand(const std::string& commandName) {
    return writePluginViewCommandRequest("view_window_command", commandName, "");
}

void Application::notifyPluginViewClosed(int id) {
    if (id <= 0) return;
    try {
        fs::path bridge = fs::path(paths_.localDir) / "PluginBridge";
        fs::create_directories(bridge);
        nlohmann::json j;
        j["type"] = "view_closed";
        j["id"] = id;
        fs::path request = bridge / (std::to_string(SDL_GetTicks()) + "-" + std::to_string(id) + "-view_closed.request.json");
        std::ofstream f(request, std::ios::binary | std::ios::trunc);
        if (f) f << j.dump();
    } catch (...) {}
}

void Application::update() {
    pollBuild();
    pollPluginStart();
    if (!syntaxLibraryApplied_ && SyntaxLibrary::shared().ready()) {  // syntaxes finished loading: use them for the open file
        syntaxLibraryApplied_ = true;
        if (!warmIdle_) { detectSyntax(); syntaxDirty_ = true; }
    }
    if (!warmIdle_) {
        uint32_t t = SDL_GetTicks();
        if (warmNextSpareCheck_ == 0) warmNextSpareCheck_ = t + 4000;  // let this window finish starting first
        else if (t >= warmNextSpareCheck_) { warmNextSpareCheck_ = t + 20000; ensureWarmSpare(); }
    }
    pollExternalChanges();
    trackSelectionHistory();
    pollConsoleLog();
    for (int i = 0; i < 24; ++i) pollPluginBridge();   // a burst of plugin requests is drained within the frame
    pollCompletionDoc();
    pollPluginEvents();
    if (autoScrollActive_) {
        uint32_t now = SDL_GetTicks();
        float elapsed = std::min(50u, now - autoScrollLastTick_) / 16.667f;
        autoScrollLastTick_ = now;
        float distance = (float)mouseY_ - autoScrollAnchorY_;
        if (std::abs(distance) > 8.f) {
            int wh = 0; SDL_GetWindowSize(window_, nullptr, &wh);
            float lineStep = fontAtlas().lineHeight();
            float viewH = (float)wh - titlebar_->height() - tabBarH_ - statusbar_->height();
            float maxScroll = std::max(0.f, totalLines() * lineStep - viewH);
            float speed = (distance > 0.f ? 1.f : -1.f) * (std::abs(distance) - 8.f) * 0.12f;
            scrollY_ = std::clamp(scrollY_ + speed * elapsed, 0.f, maxScroll);
        }
    }
    float binaryLineStep = std::max(1.f, (float)fontSize_ * 1.5f);
    if (binaryView_ && binaryLoadedBytes_ < binaryFileSize_ && scrollY_ + binaryLineStep * 48.f >= totalLines() * binaryLineStep) loadMoreBinaryText();
    if (tabDropPreview_ && SDL_GetTicks() - tabDropPreviewTick_ > 1500) { tabDropPreview_ = false; tabDropPreviewLabel_.clear(); }
    if (sidebarRefreshPending_.exchange(false) && !sidebarRoot_.empty()) {
        sidebarTree_.children.clear();
        buildSidebarNode(sidebarTree_);
        refreshGitStatus();
    } else if (sidebarVisible_ && !sidebarRoot_.empty() && SDL_GetTicks() - gitStatusAt_ > 20000) refreshGitStatus();
    if (syntaxDirty_) {
        syntax_->parse(textBuffer);
        syntaxDirty_ = false;
    }
}
void Application::updateTitle() {
    std::string t = openFile_; if (dirty_) t += "\xe2\x80\xa2"; t += " - Moreno Text";
    titlebar_->setTitle(t); SDL_SetWindowTitle(window_, t.c_str());
}

void Application::render() {
    GLRenderer::beginFrame();
    fontAtlas().resetMeasureCache();
    uint64_t fpsNow = SDL_GetPerformanceCounter();
    if (fpsLastCounter_ != 0) {
        double dtMs = (double)(fpsNow - fpsLastCounter_) * 1000.0 / (double)SDL_GetPerformanceFrequency();
        fpsSmoothedMs_ = fpsSmoothedMs_ <= 0.f ? (float)dtMs : fpsSmoothedMs_ * 0.9f + (float)dtMs * 0.1f;
    }
    fpsLastCounter_ = fpsNow;
    solidVerts_.clear();
    auto addSolid = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
        solidVerts_.insert(solidVerts_.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
    };
    auto flushSolid = [&] {
        if (solidVerts_.empty()) return;
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, solidVerts_.size()*sizeof(float), solidVerts_.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(solidVerts_.size()/8));
        glBindVertexArray(0); GLRenderer::setDrawMode(0); solidVerts_.clear();
    };
    updateTitle();
    int ww, wh; SDL_GetWindowSize(window_, &ww, &wh);
    float fww = (float)ww, fwh = (float)wh;
    normalizeEditorGroups();
    float sidebarOffset = sidebarVisible_ ? sidebarWidth_ : 0.f;
    size_t groupCount = std::max<size_t>(1, editorGroups_.size());
    if (activeGroup_ >= groupCount) activeGroup_ = groupCount - 1;
    float groupAreaLeft = sidebarOffset;
    float groupAreaW = std::max(1.f, fww - groupAreaLeft);
    size_t gridCols = 1, gridRows = 1;
    layoutGrid(groupCount, gridCols, gridRows);
    float groupW = gridCols > 1 ? groupAreaW / (float)gridCols : groupAreaW;
    bool drawMinimap = minimapVisible_ && groupW > 260.f;
    float mmW = drawMinimap ? std::min(minimap_->width(), std::max(0.f, groupW * 0.18f)) : 0.f;
    float scrollbarW = drawMinimap ? 0.f : 10.f;
    float tbH = titlebar_->height() + tabBarH_;
    float sbH = statusbar_->height();
    float findPanelH = find_.active ? (find_.replaceActive ? 62.f : 30.f) : 0.f;
    // The active pane's top and bottom stand in for the window's while it is drawn; restored before the status bar.
    const float windowTbH = tbH, windowSbH = sbH, windowFindPanelH = findPanelH;
    PaneRect activeRect = paneRectFor(activeGroup_, groupCount, groupAreaLeft, fww, windowTbH, fwh - windowSbH);
    float activePaneLeft = activeRect.l;
    float activePaneRight = activeRect.r;
    tbH = activeRect.t; sbH = fwh - activeRect.b;
    if (activeRect.b < fwh - windowSbH - 0.5f) findPanelH = 0.f;
    float lineStep = fontAtlas().lineHeight();
    float textOriginY = tbH + fontAtlas().ascent() + 5.0f;
    size_t lineCount = totalLines();
    size_t firstVisibleLine = (size_t)(scrollY_ / lineStep);
    ensureLargeFileWindowForLine(firstVisibleLine);
    lineCount = totalLines();
    size_t currentLine = lineOfPos(selections_[0].cursor);
    size_t currentCol = colOfPos(selections_[0].cursor);
    size_t firstRenderLine = firstVisibleLine > 2 ? firstVisibleLine - 2 : 0;
    size_t lastRenderLine = lineCount > 0 ? std::min(lineCount - 1, (size_t)((scrollY_ + (fwh - sbH - findPanelH - tbH)) / lineStep) + 3) : 0;
    float firstVisibleY = textOriginY + firstVisibleLine * lineStep - scrollY_;
    bool externalPopupWindow = useExternalPopupWindow();
    deferPopupDraw_ = externalPopupWindow && (titlebar_->isMenuOpen() || tabDropdownOpen_ || tabContextOpen_ || sidebarContextOpen_ || editorContextOpen_ ||
        statusPopup_ != StatusPopup::None ||
        (acActive_ && !acItems_.empty()));
    if (activeTab_ < tabs_.size()) {
        tabs_[activeTab_].fileName = openFile_.empty() ? "untitled" : openFile_;
        tabs_[activeTab_].filePath = openFilePath_;
        tabs_[activeTab_].dirty = dirty_;
    }

    drawTabBar(uiFontAtlas(), fww, titlebar_->height());
    drawSidebar(uiFontAtlas(), fwh, windowTbH, windowSbH);

    float gutterW = gutter_->width();
    static std::unordered_map<std::string, std::unique_ptr<SyntaxHighlighter>> previewSyntaxCache;
    auto previewSyntaxForTab = [&](const TabBuffer& tab) -> SyntaxHighlighter& {
        std::string key;
        if (!tab.pluginSyntax.empty()) key = "plugin|" + tab.pluginSyntax + "|" + tab.pluginColorScheme;
        else {
            std::string path = !tab.filePath.empty() ? tab.filePath : tab.fileName;
            std::string ext = fs::path(path).extension().string();
            if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
            key = "ext|" + ext;
        }
        auto it = previewSyntaxCache.find(key);
        if (it != previewSyntaxCache.end()) return *it->second;
        auto highlighter = std::make_unique<SyntaxHighlighter>();
        if (!tab.pluginSyntax.empty()) highlighter->setPluginSyntax(tab.pluginSyntax, tab.pluginColorScheme);
        else {
            std::string path = !tab.filePath.empty() ? tab.filePath : tab.fileName;
            std::string ext = fs::path(path).extension().string();
            if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
            highlighter->setLanguage(ext);
        }
        auto& ref = *highlighter;
        previewSyntaxCache.emplace(std::move(key), std::move(highlighter));
        return ref;
    };
    for (size_t gi = 0; gi < groupCount; ++gi) {
        if (gi == activeGroup_) continue;
        size_t tabIndex = editorGroups_[gi].tab;
        if (tabIndex >= tabs_.size()) continue;
        PaneRect paneRect = paneRectFor(gi, groupCount, groupAreaLeft, fww, windowTbH, fwh - windowSbH);
        float paneLeft = paneRect.l;
        float paneRight = paneRect.r;
        float tbH = paneRect.t;                 // this pane's own top and bottom
        float sbH = fwh - paneRect.b;
        float findPanelH = paneRect.b < fwh - windowSbH - 0.5f ? 0.f : windowFindPanelH;
        if (paneRect.b < fwh - windowSbH - 0.5f) addSolid(paneLeft, paneRect.b - 1.f, paneRight, paneRect.b, 0.35f, 0.37f, 0.43f, 1.f);  // divider under panes in upper rows
        const auto& tab = tabs_[tabIndex];
        auto& paneSyntax = previewSyntaxForTab(tab);
        auto bg = paneSyntax.backgroundColor();
        auto gutterBg = paneSyntax.gutterColor();
        addSolid(paneLeft, tbH, paneRight, fwh - sbH - findPanelH, bg.r, bg.g, bg.b, 1.f);
        addSolid(paneLeft, tbH, paneLeft + gutterW, fwh - sbH - findPanelH, gutterBg.r, gutterBg.g, gutterBg.b, 1.f);
        addSolid(paneRight - 1.f, tbH, paneRight, fwh - sbH, 0.35f, 0.37f, 0.43f, 1.f);
        flushSolid();
        glEnable(GL_SCISSOR_TEST);
        GLRenderer::scissor((int)paneLeft, (int)sbH, (int)std::max(1.f, paneRight - paneLeft - 1.f), wh - (int)(tbH + sbH));
        const std::string& preview = tab.text;
        float yPreview = tbH + fontAtlas().ascent() + 4.f - tab.scrollY;
        size_t line = 0, pos = 0;
        size_t maxLines = 0;
        while (pos <= preview.size() && yPreview < fwh - sbH) {
            size_t end = preview.find('\n', pos);
            if (end == std::string::npos) end = preview.size();
            if (yPreview + lineStep >= tbH) {
                std::string lineNo = std::to_string(line + 1);
                float lw = fontAtlas().measureText(lineNo);
                fontAtlas().drawText(lineNo, paneLeft + gutterW - lw - 8.f, yPreview, 0.45f, 0.45f, 0.50f, 1.f);
                std::string_view text(preview.data() + pos, end - pos);
                auto tokens = paneSyntax.highlightLine(text, pos);
                float cx = paneLeft + gutterW + 8.f;
                float clipLeft = paneLeft + gutterW + 8.f;
                float clipRight = paneRight - 8.f;
                if (tokens.empty()) {
                    auto& c = paneSyntax.scopeColor(0);
                    fontAtlas().drawTextClipped(text, cx, yPreview, clipLeft, clipRight, c.r, c.g, c.b, 1.f);
                } else {
                    size_t prevEnd = 0;
                    for (auto& tok : tokens) {
                        if (tok.start > pos + prevEnd) {
                            auto& c = paneSyntax.scopeColor(0);
                            std::string_view gap(preview.data() + pos + prevEnd, tok.start - pos - prevEnd);
                            fontAtlas().drawTextClipped(gap, cx, yPreview, clipLeft, clipRight, c.r, c.g, c.b, 1.f);
                            cx += fontAtlas().measureText(gap);
                        }
                        auto& c = paneSyntax.scopeColor(tok);
                        std::string_view tokText(preview.data() + tok.start, tok.length);
                        fontAtlas().drawTextClipped(tokText, cx, yPreview, clipLeft, clipRight, c.r, c.g, c.b, 1.f);
                        cx += fontAtlas().measureText(tokText);
                        prevEnd = (tok.start - pos) + tok.length;
                        if (cx > clipRight) break;
                    }
                    if (prevEnd < end - pos) {
                        auto& c = paneSyntax.scopeColor(0);
                        std::string_view rest(preview.data() + pos + prevEnd, end - pos - prevEnd);
                        fontAtlas().drawTextClipped(rest, cx, yPreview, clipLeft, clipRight, c.r, c.g, c.b, 1.f);
                    }
                }
            }
            if (end >= preview.size()) break;
            pos = end + 1;
            ++line;
            ++maxLines;
            yPreview += lineStep;
            if (maxLines > 2000) break;
        }
        glDisable(GL_SCISSOR_TEST);
    }

    float gutterRight = activePaneLeft + gutterW;
    float textX = gutterRight + 8.0f;
    float editorRight = activePaneRight - mmW - scrollbarW;
    float editorWidth = editorRight - textX;
    computeMaxLineWidth();
    float maxScrollX = (!wordWrap_ && editorWidth > 0.f) ? std::max(0.f, maxLineWidth_ - editorWidth) : 0.f;
    if (scrollX_ > maxScrollX) scrollX_ = maxScrollX;
    if (scrollX_ < 0.f || wordWrap_) scrollX_ = 0.f;
    bool horizontalScrollbarVisible = !wordWrap_ && maxScrollX > 0.f;
    float hScrollbarH = horizontalScrollbarVisible ? 12.f : 0.f;
    float editorBottom = fwh - sbH - findPanelH - hScrollbarH;
    float drawTextX = textX - scrollX_;
    auto editorBg = syntax_->backgroundColor();
    addSolid(activePaneLeft, tbH, editorRight, editorBottom, editorBg.r, editorBg.g, editorBg.b, 1.f);
    flushSolid();
    gutter_->setRelative(relNums_);
    gutter_->draw(fontAtlas(), lineCount, currentLine, firstVisibleLine, activePaneLeft, firstVisibleY, lineStep, fwh - sbH, tbH);
    drawModificationMarkers(gutterRight, textOriginY, lineStep, tbH, editorBottom);
    drawPluginGutterIcons(gutterRight, textOriginY, lineStep, tbH, editorBottom, firstRenderLine, lastRenderLine);
    flushSolid();

    glEnable(GL_SCISSOR_TEST);
    GLRenderer::scissor((int)gutterRight, (int)(sbH + hScrollbarH), (int)std::max(1.f, editorRight - gutterRight), wh - (int)(tbH + sbH + hScrollbarH));

    {
        float cy = textOriginY + currentLine * lineStep - scrollY_;
        if (cy + lineStep >= tbH && cy <= editorBottom) {
            auto lineBg = syntax_->lineHighlightColor();
            addSolid(gutterRight, cy, editorRight, cy + lineStep, lineBg.r, lineBg.g, lineBg.b, 1.f);
        }
    }
    if (spellCheck_ && spell_.loaded() && !wordWrap_) {
        for (size_t ln = firstRenderLine; ln <= lastRenderLine && ln < totalLines(); ++ln) {
            if (isFolded(ln)) continue;
            float uy = textOriginY + ln * lineStep - scrollY_ + lineStep - 2.f;
            if (uy < tbH || uy > editorBottom) continue;
            size_t lineStartPos = lineStartForLine(ln);
            for (auto& [ws, we] : misspelledInLine(ln)) {
                float ux0 = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data() + lineStartPos, ws));
                float ux1 = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data() + lineStartPos, we));
                for (float ux = ux0; ux < ux1; ux += 4.f) addSolid(ux, uy + ((static_cast<int>((ux - ux0) / 4.f) & 1) ? 1.f : 0.f), std::min(ux + 3.f, ux1), uy + 1.5f + ((static_cast<int>((ux - ux0) / 4.f) & 1) ? 1.f : 0.f), 0.92f, 0.32f, 0.32f, 1.f);
            }
        }
    }
    for (int ruler : rulers_) {
        if (ruler <= 0) continue;
        float rx = drawTextX + fontAtlas().measureText(std::string(static_cast<size_t>(ruler), '0'));
        if (rx > gutterRight && rx < editorRight) {
            auto rc = syntax_->lineHighlightColor();
            addSolid(rx, tbH, rx + 1.f, editorBottom, std::min(1.f, rc.r + 0.08f), std::min(1.f, rc.g + 0.08f), std::min(1.f, rc.b + 0.08f), 1.f);
        }
    }

    drawEditorHighlights(drawTextX, textOriginY, lineStep, tbH, editorBottom, firstRenderLine, lastRenderLine, gutterRight, editorRight);

    for (auto& s : selections_) {
        if (!s.hasSelection()) continue;
        size_t a = s.min(), b = s.max();
        size_t startLine = lineOfPos(a), endLine = lineOfPos(b);
        size_t la = startLine, lb = endLine;
        if (lb < firstRenderLine || la > lastRenderLine) continue;
        la = std::max(la, firstRenderLine);
        lb = std::min(lb, lastRenderLine);
        float prevSx = 0.f, prevEx = 0.f;
        for (size_t ln = la; ln <= lb; ++ln) {
            if (isFolded(ln)) continue;
            size_t ls = lineStartForLine(ln), le = lineEnd(ls);
            size_t ss = (ln == startLine) ? a : ls;
            size_t se = (ln == endLine) ? b : le;
            ss = std::clamp(ss, ls, le);
            se = std::clamp(se, ls, le);
            if (ss == se && ln != endLine) se = le;
            float sy = textOriginY + ln * lineStep - scrollY_;
            if (sy + lineStep < tbH || sy > editorBottom) continue;
            float sx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data() + ls, ss - ls));
            float ex = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data() + ls, se - ls));
            addSolid(sx, sy, ex, sy + lineStep, accentColor_.r, accentColor_.g, accentColor_.b, 0.35f);
            if (selBorder_) {
                auto edge = [&](float x0, float x1, float y) { if (x1 > x0) addSolid(x0, y, x1, y + 1.f, accentColor_.r, accentColor_.g, accentColor_.b, 0.9f); };
                float ey = sy + lineStep - 1.f;
                addSolid(sx, sy, sx + 1.f, sy + lineStep, accentColor_.r, accentColor_.g, accentColor_.b, 0.9f);
                addSolid(ex - 1.f, sy, ex, sy + lineStep, accentColor_.r, accentColor_.g, accentColor_.b, 0.9f);
                if (ln == la || ln == startLine) edge(sx, ex, sy);
                else { edge(sx, std::min(ex, prevSx), sy); edge(std::max(sx, prevEx), ex, sy); edge(prevSx, std::min(prevEx, sx), sy); edge(std::max(prevSx, ex), prevEx, sy); }
                if (ln == endLine) edge(sx, ex, ey);
                prevSx = sx; prevEx = ex;
            }
        }
    }

    if (find_.active && !find_.matches.empty()) {
        size_t qLen = find_.query.empty() ? 1 : find_.query.size();
        for (size_t mi = 0; mi < find_.matches.size(); ++mi) {
            size_t m = find_.matches[mi]; size_t ln = lineOfPos(m); size_t ls = lineStartForLine(ln);
            if (ln < firstRenderLine || ln > lastRenderLine) continue;
            float sy = textOriginY + ln * lineStep - scrollY_;
            if (sy + lineStep < tbH || sy > editorBottom) continue;
            float sx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, m-ls));
            float ex = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, m+qLen-ls));
            bool cur = (mi == find_.currentMatch);
            addSolid(sx, sy, ex, sy + lineStep, cur?0.8f:0.6f, cur?0.7f:0.6f, 0.2f, 0.5f);
        }
    }
    // text lines with syntax highlighting
    // indent guides + fold ... + whitespace dots
    float spaceWidth = fontAtlas().measureText(" ");
    float y = textOriginY - scrollY_;
    size_t lineIdx = 0, lStart = 0;
    // build indent guide data: track per-line indent
    computeLineIndents();
    // draw indent guides (vertical 1px lines at each indent level)
    {
        float gy = textOriginY + firstRenderLine * lineStep - scrollY_;
        for (size_t ln = firstRenderLine; ln <= lastRenderLine && ln < totalLines(); ++ln) {
            if (isFolded(ln)) continue;
            if (gy + lineStep < tbH) { gy += lineStep; continue; }
            if (gy > fwh) break;
            int indent = (ln < lineIndents_.size()) ? lineIndents_[ln] : 0;
            int cursorIndent = (currentLine < lineIndents_.size()) ? lineIndents_[currentLine] : 0;
            int activeLvl = cursorIndent > 0 ? ((cursorIndent - 1) / tabSize_) * tabSize_ : 0;
            for (int lvl = tabSize_; lvl <= indent; lvl += tabSize_) {
                float gx = drawTextX + lvl * spaceWidth;
                bool active = activeLvl > 0 && lvl == activeLvl;
                if (active) addSolid(gx, gy, gx + 1, gy + lineStep, 0.420f, 0.447f, 0.502f, 0.75f);
                else addSolid(gx, gy, gx + 1, gy + lineStep, 0.294f, 0.314f, 0.345f, 0.55f);
            }
            gy += lineStep;
        }
    }

    flushSolid();
    // text lines
    y = textOriginY + firstRenderLine * lineStep - scrollY_;
    lineIdx = firstRenderLine; lStart = lineStartForLine(firstRenderLine);
    while (lStart <= textBuffer.size()) {
        size_t lEnd = textBuffer.find('\n', lStart);
        if (lEnd == std::string::npos) lEnd = textBuffer.size();
        if (!isFolded(lineIdx) && y + lineStep > tbH && y < editorBottom) {
            std::string_view line(textBuffer.data() + lStart, lEnd - lStart);
            auto tokens = syntax_->highlightLine(line, lStart);
            if (tokens.empty()) {
                auto& c = syntax_->scopeColor(0);
                fontAtlas().drawTextClipped(line, drawTextX, y, textX, editorRight, c.r, c.g, c.b, 1.0f);
            } else {
                float cx = drawTextX;
                size_t prevEnd = 0;
                for (auto& tok : tokens) {
                    if (tok.start > lStart + prevEnd) {
                        auto& c = syntax_->scopeColor(0);
                        std::string_view gap(textBuffer.data() + lStart + prevEnd, tok.start - lStart - prevEnd);
                        fontAtlas().drawTextClipped(gap, cx, y, textX, editorRight, c.r, c.g, c.b, 1.0f);
                        cx += fontAtlas().measureText(gap);
                    }
                    auto& c = syntax_->scopeColor(tok);
                    std::string_view tokText(textBuffer.data() + tok.start, tok.length);
                    int style = syntax_->scopeStyle(tok);
                    if (style & 1) boldFontAtlas().drawTextClipped(tokText, cx, y, textX, editorRight, c.r, c.g, c.b, 1.0f);
                    else if (style & 2) fontAtlas().drawTextItalic(tokText, cx, y, 1.f, c.r, c.g, c.b, 1.0f);
                    else fontAtlas().drawTextClipped(tokText, cx, y, textX, editorRight, c.r, c.g, c.b, 1.0f);
                    cx += fontAtlas().measureText(tokText);
                    prevEnd = (tok.start - lStart) + tok.length;
                    if (cx > editorRight) break;
                }
                if (prevEnd < lEnd - lStart) {
                    auto& c = syntax_->scopeColor(0);
                    std::string_view rest(textBuffer.data() + lStart + prevEnd, lEnd - lStart - prevEnd);
                    fontAtlas().drawTextClipped(rest, cx, y, textX, editorRight, c.r, c.g, c.b, 1.0f);
                }
            }
            if (isFoldStart(lineIdx)) {
                float ellipsisX = drawTextX + fontAtlas().measureText(line) + fontAtlas().measureText(" ");
                fontAtlas().drawText("...", ellipsisX, y, 0.55f, 0.55f, 0.60f, 1.f);
            }
        }
        y += isFolded(lineIdx) ? 0 : lineStep;
        ++lineIdx; lStart = lEnd + 1;
        if (lineIdx > lastRenderLine || y > fwh) break;
    }
    drawPluginPhantoms(drawTextX, textOriginY, lineStep, tbH, editorBottom, firstRenderLine, lastRenderLine, textX, editorRight);

    {
        for (auto& s : selections_) {
            if (!s.hasSelection()) continue;
            size_t sa = s.min(), sb = s.max();
            size_t la = lineOfPos(sa), lb = lineOfPos(sb);
            if (lb < firstRenderLine || la > lastRenderLine) continue;
            la = std::max(la, firstRenderLine);
            lb = std::min(lb, lastRenderLine);
            for (size_t ln = la; ln <= lb; ++ln) {
                size_t ls = lineStartForLine(ln), le = lineEnd(ls);
                size_t start = std::max(sa, ls);
                size_t end = std::min(sb, le);
                float wy = textOriginY + ln * lineStep - scrollY_;
                if (wy + lineStep < tbH || wy > editorBottom) continue;
                for (size_t pos = start; pos < end; ++pos) {
                char c = textBuffer[pos];
                if (c != ' ' && c != '\t') continue;
                float wx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data() + ls, pos - ls));
                if (c == ' ') {
                    float cx = wx + spaceWidth / 2.f, cy = wy + lineStep / 2.f, r = 1.2f;
                    addSolid(cx-r, cy-r, cx+r, cy+r, 0.45f, 0.45f, 0.5f, 0.6f);
                } else {
                    float cx = wx + 2.f, cy = wy + lineStep * 0.3f;
                    addSolid(cx, cy, cx+5, cy+lineStep*0.2f, 0.45f, 0.45f, 0.5f, 0.6f);
                    addSolid(cx, cy+lineStep*0.4f, cx+5, cy+lineStep*0.2f, 0.45f, 0.45f, 0.5f, 0.6f);
                }
                }
            }
        }
    }

    {
        std::vector<float> fv;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            fv.insert(fv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        auto tri = [&](float x0,float y0,float x1,float y1,float x2,float y2,float r,float g,float b,float a) {
            fv.insert(fv.end(),{x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x2,y2,0,0,r,g,b,a});
        };
        float gy = textOriginY + firstRenderLine * lineStep - scrollY_;
        float gutterEdge = activePaneLeft + gutter_->width();
        bool gutterHot = mouseX_ >= (int)activePaneLeft && mouseX_ < (int)gutterEdge && mouseY_ >= (int)tbH && mouseY_ < (int)editorBottom;
        for (size_t ln = firstRenderLine; ln <= lastRenderLine && ln < totalLines(); ++ln) {
            if (isFolded(ln)) continue;
            if (gy + lineStep < tbH || gy > editorBottom) { gy += lineStep; continue; }
            bool foldable = isFoldableLine(ln) || isFoldStart(ln);
            if (foldable && fadeFold_ && !gutterHot && !isFoldStart(ln)) foldable = false;   // fade_fold_buttons: arrows appear while the mouse is over the gutter
            if (foldable) {
                float tx = 6.f, ty = gy + lineStep / 2.f - 4.f;
                if (isFoldStart(ln)) tri(tx, ty, tx, ty + 8.f, tx + 7.f, ty + 4.f, 0.72f, 0.72f, 0.76f, 1.f);
                else tri(tx, ty + 2.f, tx + 8.f, ty + 2.f, tx + 4.f, ty + 8.f, 0.55f, 0.55f, 0.60f, 1.f);
            }
            if (bookmarks_.count((int)ln)) {
                float cx = gutter_->width() - 14.f, cy = gy + lineStep / 2.f;
                float r = 3.f;
                tri(cx - r, cy - r, cx + r, cy - r, cx, cy + r, 0.75f, 0.65f, 0.25f, 1.f);
                tri(cx - r, cy + r, cx + r, cy + r, cx, cy - r, 0.75f, 0.65f, 0.25f, 1.f);
                tri(cx - r, cy - r, cx, cy + r, cx - r, cy + r, 0.75f, 0.65f, 0.25f, 1.f);
                tri(cx + r, cy - r, cx, cy + r, cx + r, cy + r, 0.75f, 0.65f, 0.25f, 1.f);
            }
            gy += lineStep;
        }
        if (!fv.empty()) { GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo()); glBufferData(GL_ARRAY_BUFFER, fv.size()*sizeof(float), fv.data(), GL_DYNAMIC_DRAW); glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(fv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0); }
    }

    uint32_t cursorNowMs = SDL_GetTicks();
    uint32_t blinkMs = (uint32_t)caretBlinkMs_;
    float caretAlpha = 1.f;
    bool cursorVisible = true;
    if (caretStyle_ == "solid") cursorVisible = true;
    else if (caretStyle_ == "blink") cursorVisible = (cursorNowMs - cursorLastInputTicks_ < 1000u) || (((cursorNowMs / blinkMs) % 2u) == 0u);
    else {   // smooth and phase fade in and out; the caret stays solid while typing
        if (cursorNowMs - cursorLastInputTicks_ >= 1000u) {
            float phase = (float)(cursorNowMs % (blinkMs * 2u)) / (float)(blinkMs * 2u);
            caretAlpha = 0.5f + 0.5f * std::cos(phase * 6.2831853f);
        }
    }
    if (cursorVisible) for (auto& s : selections_) {
        size_t cl = lineOfPos(s.cursor), ls = lineStartForLine(cl);
        float cx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, s.cursor-ls));
        float cy = textOriginY + cl * lineStep - scrollY_;
        if (cy + lineStep < tbH || cy > editorBottom) continue;
        float ct = cy, cb = cy + fontAtlas().ascent() - fontAtlas().descent();
        float cw = caretWide_ ? 4.f : 2.5f;
        if (caretBlock_ || overwrite_) {
            float adv = s.cursor < textBuffer.size() && textBuffer[s.cursor] != '\n' ? (float)fontAtlas().getGlyph((uint8_t)textBuffer[s.cursor]).advance : fontAtlas().measureText(" ");
            cw = std::max(adv, 4.f);
            addSolid(cx, ct, cx + cw, cb, 0.82f, 0.98f, 1.0f, 0.55f * caretAlpha);
        } else addSolid(cx, ct, cx + cw, cb, 0.82f, 0.98f, 1.0f, caretAlpha);
    }
    if (autoScrollActive_) {
        float x = autoScrollAnchorX_, y = autoScrollAnchorY_;
        addSolid(x - 5.f, y - 7.f, x + 5.f, y - 6.f, 0.78f, 0.82f, 0.86f, 0.95f);
        addSolid(x - 7.f, y - 5.f, x - 6.f, y + 5.f, 0.78f, 0.82f, 0.86f, 0.95f);
        addSolid(x + 6.f, y - 5.f, x + 7.f, y + 5.f, 0.78f, 0.82f, 0.86f, 0.95f);
        addSolid(x - 5.f, y + 6.f, x + 5.f, y + 7.f, 0.78f, 0.82f, 0.86f, 0.95f);
        addSolid(x - 2.f, y - 2.f, x + 2.f, y + 2.f, 0.78f, 0.82f, 0.86f, 0.95f);
        float distance = (float)mouseY_ - y;
        if (distance < -8.f) addSolid(x - 2.f, y - 11.f, x + 2.f, y - 7.f, 0.78f, 0.82f, 0.86f, 0.95f);
        else if (distance > 8.f) addSolid(x - 2.f, y + 7.f, x + 2.f, y + 11.f, 0.78f, 0.82f, 0.86f, 0.95f);
    }
    flushSolid();
    // bracket matching
    {
        auto drawBracketBox = [&](size_t pos, float r, float g, float b) {
            if (pos >= textBuffer.size()) return;
            size_t ln = lineOfPos(pos), ls = lineStartForLine(ln);
            float bx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, pos-ls));
            float by = textOriginY + ln * lineStep - scrollY_;
            if (by + lineStep < tbH || by > editorBottom) return;
            float bw = fontAtlas().getGlyph((uint8_t)textBuffer[pos]).advance;
            float ct = by, cb = by + fontAtlas().ascent() - fontAtlas().descent();
            float t = 1.f;
            addSolid(bx-t, ct-t, bx+bw+t, ct, r, g, b, 0.7f);
            addSolid(bx-t, cb, bx+bw+t, cb+t, r, g, b, 0.7f);
            addSolid(bx-t, ct, bx, cb, r, g, b, 0.7f);
            addSolid(bx+bw, ct, bx+bw+t, cb, r, g, b, 0.7f);
        };
        auto findMatch = [&](size_t pos) -> size_t {
            if (pos >= textBuffer.size()) return (size_t)-1;
            char c = textBuffer[pos];
            char openCh = 0, closeCh = 0; bool forward = true;
            if (c=='(') { openCh='('; closeCh=')'; }
            else if (c==')') { openCh='('; closeCh=')'; forward=false; }
            else if (c=='[') { openCh='['; closeCh=']'; }
            else if (c==']') { openCh='['; closeCh=']'; forward=false; }
            else if (c=='{') { openCh='{'; closeCh='}'; }
            else if (c=='}') { openCh='{'; closeCh='}'; forward=false; }
            else return (size_t)-1;
            int depth = 1;
            if (forward) { for (size_t p = pos+1; p < textBuffer.size(); ++p) { if (textBuffer[p]==openCh) ++depth; else if (textBuffer[p]==closeCh) { if (--depth==0) return p; } } }
            else { for (size_t p = pos; p-- > 0; ) { if (textBuffer[p]==closeCh) ++depth; else if (textBuffer[p]==openCh) { if (--depth==0) return p; } } }
            return (size_t)-1;
        };
        size_t cur = selections_[0].cursor;
        for (int off : {0, (cur > 0 ? -1 : 0)}) {
            size_t pos = (off == -1) ? cur - 1 : cur;
            if (pos >= textBuffer.size()) continue;
            char c = textBuffer[pos];
            if (c!='(' && c!=')' && c!='[' && c!=']' && c!='{' && c!='}') continue;
            size_t match = findMatch(pos);
            if (match != (size_t)-1) { drawBracketBox(pos, 0.325f, 0.545f, 1.f); drawBracketBox(match, 0.325f, 0.545f, 1.f); }
            else { drawBracketBox(pos, 0.878f, 0.424f, 0.459f); }
            break;
        }
    }
    glDisable(GL_SCISSOR_TEST);
    // scrollbar
    if (!drawMinimap) {
        float sbX = activePaneRight - mmW - scrollbarW;
        float contentH = totalLines() * lineStep;
        float scrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
        float viewH = fwh - tbH - sbH;
        float thumbFrac = (contentH + scrollPad > 0) ? viewH / (contentH + scrollPad) : 1.f;
        if (thumbFrac > 1.f) thumbFrac = 1.f;
        float thumbH = viewH * thumbFrac;
        if (thumbH < 20.f) thumbH = 20.f;
        float maxScroll = contentH + scrollPad - viewH;
        if (maxScroll < 0.f) maxScroll = 0.f;
        float thumbY = (maxScroll > 0) ? tbH + (scrollY_ / maxScroll) * (viewH - thumbH) : tbH;
        std::vector<float> sv;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            sv.insert(sv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        float thumbW = 4.f;
        float thumbX = sbX + (scrollbarW - thumbW) / 2.f;
        ThemeColor sbFg = ThemeEngine::instance().fgColor(), sbBg = ThemeEngine::instance().bgColor();
        float mixT = scrollbarDragging_ ? 0.45f : (scrollbarHovered_ ? 0.35f : 0.25f);
        ar(thumbX, thumbY, thumbX + thumbW, thumbY + thumbH, sbBg.r + (sbFg.r - sbBg.r) * mixT, sbBg.g + (sbFg.g - sbBg.g) * mixT, sbBg.b + (sbFg.b - sbBg.b) * mixT, 1.f);
        if (find_.active && !find_.matches.empty() && find_.matches.size() <= 2000 && totalLines() > 0) {
            float marks = (float)totalLines();
            for (size_t m : find_.matches) {
                float my = tbH + ((float)lineOfPos(m) + 0.5f) / marks * viewH;
                ar(sbX + 1.f, my - 1.f, sbX + scrollbarW - 1.f, my + 1.f, accentColor_.r, accentColor_.g, accentColor_.b, 0.9f);
            }
        }
        if (!sv.empty()) { GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo()); glBufferData(GL_ARRAY_BUFFER, sv.size()*sizeof(float), sv.data(), GL_DYNAMIC_DRAW); glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(sv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0); }
    }
    if (horizontalScrollbarVisible) {
        float trackY = fwh - sbH - findPanelH - hScrollbarH;
        float regionW = editorWidth;
        float thumbW = std::max(20.f, regionW * (regionW / maxLineWidth_));
        if (thumbW > regionW) thumbW = regionW;
        float thumbX = textX + (maxScrollX > 0.f ? (scrollX_ / maxScrollX) * (regionW - thumbW) : 0.f);
        ThemeColor hsFg = ThemeEngine::instance().fgColor(), hsBg = ThemeEngine::instance().bgColor(), hsGutter = ThemeEngine::instance().gutterColor();
        float mixT = horizontalScrollbarDragging_ ? 0.5f : (horizontalScrollbarHovered_ ? 0.4f : 0.3f);
        addSolid(textX, trackY, textX + regionW, trackY + hScrollbarH, hsGutter.r, hsGutter.g, hsGutter.b, 1.f);
        addSolid(thumbX, trackY + 3.f, thumbX + thumbW, trackY + 9.f, hsBg.r + (hsFg.r - hsBg.r) * mixT, hsBg.g + (hsFg.g - hsBg.g) * mixT, hsBg.b + (hsFg.b - hsBg.b) * mixT, 1.f);
        flushSolid();
    }
    // minimap
    if (drawMinimap) {
        float mmX = activePaneRight - mmW;
        bool mmOver = mouseX_ >= (int)mmX && mouseX_ < (int)activePaneRight && mouseY_ >= (int)tbH && mouseY_ < (int)(fwh - sbH - findPanelH);
        minimap_->setMouseOver(mmOver);
        minimap_->updateHoverFade(1.f/60.f);
        float mmContentH = lineCount * lineStep;
        float mmScrollPad = scrollPastEnd_ ? lineStep * 5.f : 0.f;
        float mmViewH = fwh - tbH - sbH - findPanelH;
        float mmMaxScroll = (mmContentH + mmScrollPad > mmViewH) ? mmContentH + mmScrollPad - mmViewH : 0.f;
        minimap_->draw(fontAtlas(), *syntax_, textBuffer, mmX, textOriginY, fwh - findPanelH, tbH, gutterW, lineStep, scrollY_, mmMaxScroll, mmOver);
    }
    if (activeRect.b < fwh - windowSbH - 0.5f) addSolid(activePaneLeft, activeRect.b - 1.f, activePaneRight, activeRect.b, 0.35f, 0.37f, 0.43f, 1.f);
    drawPluginPopup(drawTextX, textOriginY, lineStep, fww, fwh);
    tbH = windowTbH; sbH = windowSbH; findPanelH = windowFindPanelH;
    UiTheme::ChromeScope chromeScope;  // chrome text is inverted on a light theme from here on
    // status bar
    std::string branch;
    if (consoleOpen_) {
        float consoleY = fwh - sbH - consoleH_;
        addSolid(0, consoleY, fww, consoleY + consoleH_, UIC(0.08f, 0.08f, 0.10f), 0.95f);
        addSolid(0, consoleY, fww, consoleY + 1, UIC(0.30f, 0.30f, 0.35f), 1.f);
        addSolid(0, consoleY + consoleH_ - 2, fww, consoleY + consoleH_, 0.325f, 0.545f, 1.f, 0.6f);
        flushSolid();
        glEnable(GL_SCISSOR_TEST);
        GLRenderer::scissor(0, wh - (int)(consoleY + consoleH_), ww, (int)(consoleH_));
        float cy = consoleY + 4.f;
        float lineStep = fontAtlas().lineHeight();
        std::string_view buf(consoleBuffer_);
        int visibleLines = std::max(1, (int)((consoleH_ - 8.f) / lineStep));
        std::vector<size_t> lineStarts;
        lineStarts.reserve(256);
        lineStarts.push_back(0);
        for (size_t i = 0; i < buf.size(); ++i) {
            if (buf[i] == '\n' && i + 1 < buf.size()) lineStarts.push_back(i + 1);
        }
        int consoleLineCount = (int)lineStarts.size();
        int maxBack = std::max(0, consoleLineCount - visibleLines);
        if (consoleScrollY_ > (float)maxBack) consoleScrollY_ = (float)maxBack;
        if (consoleScrollY_ < 0.f) consoleScrollY_ = 0.f;
        int firstLine = std::max(0, consoleLineCount - visibleLines - (int)consoleScrollY_);
        int lastLine = std::min(consoleLineCount, firstLine + visibleLines);
        for (int li = firstLine; li < lastLine && cy + lineStep < consoleY + consoleH_; ++li) {
            size_t pos = lineStarts[(size_t)li];
            size_t nl = buf.find('\n', pos);
            if (nl == std::string::npos) nl = buf.size();
            std::string_view line(buf.data() + pos, nl - pos);
            fontAtlas().drawText(line, 8.f, cy, 0.7f, 0.72f, 0.75f, 1.f);
            cy += lineStep;
        }
        if (maxBack > 0 && consoleScrollY_ > 0.f) {
            std::string marker = "console +" + std::to_string((int)consoleScrollY_);
            float mw = fontAtlas().measureText(marker);
            fontAtlas().drawText(marker, fww - mw - 14.f, consoleY + 6.f, 0.48f, 0.62f, 0.86f, 1.f);
        }
        glDisable(GL_SCISSOR_TEST);
    }
    { std::lock_guard<std::mutex> lock(gitBranchMutex_); branch = gitBranch_; }
    statusbar_->appendSolidRects(uiFontAtlas(), solidVerts_, fww, fwh, currentLine, currentCol, branch);
    flushSolid();
    statusbar_->drawText(uiFontAtlas(), fww, fwh, currentLine, currentCol, syntax_->languageName(), useTabs_, tabSize_, branch);
    if (!pluginStatusText_.empty() && SDL_GetTicks() < pluginStatusUntil_) {
        char position[64], indent[64];
        snprintf(position, sizeof(position), "Line %zu, Col %zu", currentLine + 1, currentCol + 1);
        snprintf(indent, sizeof(indent), useTabs_ ? "Tab Size: %d" : "Spaces: %d", tabSize_);
        float statusX = 12.f + uiFontAtlas().measureText(position) + 22.f;
        if (!branch.empty()) statusX += 16.f + uiFontAtlas().measureText(branch) + 24.f;
        float statusRight = fww - 12.f - uiFontAtlas().measureText(syntax_->languageName()) - uiFontAtlas().measureText(indent) - 48.f;
        if (statusRight - statusX >= 72.f) {
            addSolid(statusX - 7.f, fwh - sbH + 2.f, statusRight + 7.f, fwh - 2.f, UIC(0.115f, 0.125f, 0.15f), 1.f);
            addSolid(statusX - 7.f, fwh - sbH + 2.f, statusX - 6.f, fwh - 2.f, UIC(0.28f, 0.34f, 0.46f), 1.f);
            addSolid(statusRight + 6.f, fwh - sbH + 2.f, statusRight + 7.f, fwh - 2.f, UIC(0.28f, 0.34f, 0.46f), 1.f);
            flushSolid();
            uiFontAtlas().drawTextClipped(pluginStatusText_, statusX, fwh - sbH + 3.f, statusX, statusRight, 0.72f, 0.78f, 0.92f, 1.f);
        }
    }
    // find bar
    if (find_.active) {
        float rowH = 28.f, barH = find_.replaceActive ? rowH * 2.f : rowH;
        float barY = fwh - sbH - barH;
        float barW = fww;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        ar(0, barY, barW, barY + barH, UIC(0.18f, 0.21f, 0.25f), 1.f);
        ar(0, barY, barW, barY + 1, UIC(0.27f, 0.30f, 0.35f), 1.f);
        if (find_.replaceActive) ar(0, barY + rowH, barW, barY + rowH + 1.f, UIC(0.25f, 0.28f, 0.32f), 1.f);
        float fieldH = 24.f;
        float toggleX = 18.f;
        float findLabelX = find_.replaceActive ? 186.f : 154.f;
        float fieldX = findLabelX + 48.f;
        float closeButtonW = 24.f;
        float closeButtonX = barW - closeButtonW - 8.f;
        auto buttonW = [&](const char* text) { return std::max(54.f, fontAtlas().measureText(text) + 28.f); };
        float findW = buttonW("Find");
        float findPrevW = buttonW("Find Prev");
        float findAllW = buttonW("Find All");
        float replaceW = buttonW("Replace");
        float replaceAllW = buttonW("Replace All");
        float replaceLeftW = std::max(findW, findAllW);
        float replaceColumnW = std::max(replaceW, replaceAllW);
        float gap = 1.f;
        float actionW = find_.replaceActive ? replaceLeftW + gap + replaceColumnW : findW + gap + findPrevW + gap + findAllW;
        float fieldW = std::max(150.f, closeButtonX - fieldX - actionW - 10.f);
        float fy = barY + 2.f;
        auto button = [&](float x, float y, float w, bool active = false) {
            ar(x, y, x + w, y + fieldH, UIC(active ? 0.28f : 0.19f, active ? 0.35f : 0.22f, active ? 0.45f : 0.26f), 1.f);
        };
        auto centeredText = [&](const char* text, float x, float y, float w) {
            float textW = fontAtlas().measureText(text);
            fontAtlas().drawText(text, x + (w - textW) * 0.5f, y + 5.f, 0.82f, 0.84f, 0.88f, 1.f);
        };
        struct TC { float r, g, b; };
        auto toggleTextRaw = [&](bool on, float r, float g, float b) -> TC {
            if (!on) return {0.58f, 0.58f, 0.62f};
            ThemeColor c = UiTheme::instance().m(r, g, b);
            return {c.r, c.g, c.b};
        };
        auto toggleBtn = [&](bool active, float x, float y) {
            button(x, y, 28.f, active);
        };
        ar(toggleX - 4.f, fy - 1.f, toggleX + 100.f, fy + fieldH + 1.f, UIC(0.14f, 0.16f, 0.19f), 1.f);
        toggleBtn(find_.regex, toggleX, fy);
        toggleBtn(find_.caseSensitive, toggleX + 34.f, fy);
        toggleBtn(find_.wholeWord, toggleX + 68.f, fy);
        ar(fieldX - 1.f, fy - 1.f, fieldX + fieldW + 1.f, fy + fieldH + 1.f, UIC(0.13f, 0.15f, 0.18f), 1.f);
        ar(fieldX, fy, fieldX + fieldW, fy + fieldH, UIC(0.27f, 0.31f, 0.36f), 1.f);
        float findButtonX = fieldX + fieldW + 8.f;
        ar(findButtonX - 1.f, fy - 1.f, closeButtonX - 5.f, fy + fieldH + 1.f, UIC(0.14f, 0.16f, 0.19f), 1.f);
        button(findButtonX, fy, find_.replaceActive ? replaceLeftW : findW);
        button(findButtonX + (find_.replaceActive ? replaceLeftW : findW) + gap, fy, find_.replaceActive ? replaceColumnW : findPrevW);
        if (!find_.replaceActive) button(findButtonX + findW + gap + findPrevW + gap, fy, findAllW);
        ar(closeButtonX, fy, closeButtonX + closeButtonW, fy + fieldH, UIC(0.18f, 0.21f, 0.25f), 1.f);
        float replaceFieldY = 0.f;
        float replaceButtonX = 0.f;
        float replaceAllButtonX = 0.f;
        if (find_.replaceActive) {
            float rfy = barY + rowH + 2.f;
            replaceFieldY = rfy;
            ar(toggleX - 4.f, rfy - 1.f, toggleX + 66.f, rfy + fieldH + 1.f, UIC(0.14f, 0.16f, 0.19f), 1.f);
            button(toggleX, rfy, 28.f);
            button(toggleX + 34.f, rfy, 28.f);
            ar(fieldX - 1.f, rfy - 1.f, fieldX + fieldW + 1.f, rfy + fieldH + 1.f, UIC(0.13f, 0.15f, 0.18f), 1.f);
            ar(fieldX, rfy, fieldX + fieldW, rfy + fieldH, UIC(0.27f, 0.31f, 0.36f), 1.f);
            replaceButtonX = findButtonX;
            replaceAllButtonX = replaceButtonX + replaceLeftW + gap;
            ar(replaceButtonX - 1.f, rfy - 1.f, closeButtonX - 5.f, rfy + fieldH + 1.f, UIC(0.14f, 0.16f, 0.19f), 1.f);
            button(replaceButtonX, rfy, replaceLeftW);
            button(replaceAllButtonX, rfy, replaceColumnW);
        }
        flushSolid();
        auto drawFieldEdit = [&](const std::string& text, size_t cur, size_t anc, float x, float y, bool focused) {
            cur = std::min(cur, text.size()); anc = std::min(anc, text.size());
            if (cur != anc) {
                size_t a = std::min(cur, anc), b = std::max(cur, anc);
                float sx = x + fontAtlas().measureText(text.substr(0, a)), sw = fontAtlas().measureText(text.substr(a, b - a));
                addSolid(sx, y - 1.f, sx + sw, y + fieldH - 7.f, 0.22f, 0.36f, 0.65f, 0.95f);
            }
            if (focused) { float cx = x + fontAtlas().measureText(text.substr(0, cur)); addSolid(cx, y - 1.f, cx + 1.f, y + fieldH - 7.f, 0.88f, 0.88f, 0.92f, 1.f); }
            flushSolid();
        };
        drawFieldEdit(find_.query, find_.qCur, find_.qAnc, fieldX + 6.f, fy + 4.f, findFocus_ == 0 && !findEditorFocus_);
        if (find_.replaceActive) drawFieldEdit(find_.replace, find_.rCur, find_.rAnc, fieldX + 6.f, replaceFieldY + 4.f, findFocus_ == 1 && !findEditorFocus_);
        std::string findText = find_.query;
        fontAtlas().drawText(".*", toggleX + 6.f, fy + 5.f, toggleTextRaw(find_.regex, 0.95f, 0.86f, 0.95f).r, toggleTextRaw(find_.regex, 0.95f, 0.86f, 0.95f).g, toggleTextRaw(find_.regex, 0.95f, 0.86f, 0.95f).b, 1.f);
        fontAtlas().drawText("Aa", toggleX + 39.f, fy + 5.f, toggleTextRaw(find_.caseSensitive, 0.95f, 0.86f, 0.95f).r, toggleTextRaw(find_.caseSensitive, 0.95f, 0.86f, 0.95f).g, toggleTextRaw(find_.caseSensitive, 0.95f, 0.86f, 0.95f).b, 1.f);
        fontAtlas().drawText("\\b", toggleX + 73.f, fy + 5.f, toggleTextRaw(find_.wholeWord, 0.95f, 0.86f, 0.95f).r, toggleTextRaw(find_.wholeWord, 0.95f, 0.86f, 0.95f).g, toggleTextRaw(find_.wholeWord, 0.95f, 0.86f, 0.95f).b, 1.f);
        fontAtlas().drawText("Find:", findLabelX, fy + 5.f, 0.78f, 0.78f, 0.82f, 1.f);
        fontAtlas().drawText(findText, fieldX + 6.f, fy + 4.f, 0.85f, 0.85f, 0.88f, 1.f);
        if (!find_.matches.empty()) {
            std::string mc = std::to_string(find_.matches.size()) + " matches";
            float mcW = fontAtlas().measureText(mc);
            fontAtlas().drawText(mc, fieldX + fieldW - mcW - 8.f, fy + 4.f, 0.5f, 0.5f, 0.55f, 1.f);
        } else if (!find_.query.empty()) {
            float mw = fontAtlas().measureText("No matches");
            fontAtlas().drawText("No matches", fieldX + fieldW - mw - 8.f, fy + 4.f, 0.6f, 0.3f, 0.3f, 1.f);
        }
        centeredText("Find", findButtonX, fy, find_.replaceActive ? replaceLeftW : findW);
        centeredText(find_.replaceActive ? "Replace" : "Find Prev", findButtonX + (find_.replaceActive ? replaceLeftW : findW) + gap, fy, find_.replaceActive ? replaceColumnW : findPrevW);
        if (!find_.replaceActive) centeredText("Find All", findButtonX + findW + gap + findPrevW + gap, fy, findAllW);
        fontAtlas().drawText("\xc3\x97", closeButtonX + 7.f, fy + 4.f, 0.65f, 0.65f, 0.68f, 1.f);
        if (find_.replaceActive) {
            std::string repText = find_.replace;
            fontAtlas().drawText("AB", toggleX + 4.f, replaceFieldY + 5.f, 0.58f, 0.58f, 0.62f, 1.f);
            fontAtlas().drawText("<>", toggleX + 38.f, replaceFieldY + 5.f, 0.58f, 0.58f, 0.62f, 1.f);
            fontAtlas().drawText("Replace:", findLabelX - 28.f, replaceFieldY + 5.f, 0.78f, 0.78f, 0.82f, 1.f);
            fontAtlas().drawText(repText, fieldX + 6.f, replaceFieldY + 4.f, 0.85f, 0.85f, 0.88f, 1.f);
            centeredText("Find All", replaceButtonX, replaceFieldY, replaceLeftW);
            centeredText("Replace All", replaceAllButtonX, replaceFieldY, replaceColumnW);
        }
    }
    // goto overlay
    if (goto_.active) {
        float ow = 400.f, oh = 200.f, ox = (fww - ow) / 2.f, oy = tbH + 20.f;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        ar(ox, oy, ox + ow, oy + oh, UIC(0.15f, 0.15f, 0.18f), 0.97f);
        ar(ox, oy, ox + ow, oy + 28, UIC(0.12f, 0.12f, 0.14f), 1.f);
        // selected item highlight
        if (goto_.selected >= 0 && goto_.selected < (int)goto_.items.size())
            ar(ox, oy + 28 + goto_.selected * 22, ox + ow, oy + 28 + (goto_.selected + 1) * 22, UIC(0.22f, 0.28f, 0.42f), 1.f);
        flushSolid();
        {
            float tx = ox + 8.f + fontAtlas().measureText("Goto: ");
            size_t gc = std::min(goto_.cur, goto_.query.size()), ga = std::min(goto_.anc, goto_.query.size());
            if (gc != ga) {
                size_t a = std::min(gc, ga), b = std::max(gc, ga);
                float sx = tx + fontAtlas().measureText(goto_.query.substr(0, a)), sw = fontAtlas().measureText(goto_.query.substr(a, b - a));
                addSolid(sx, oy + 4.f, sx + sw, oy + 24.f, 0.22f, 0.36f, 0.65f, 0.95f);
            }
            float cx = tx + fontAtlas().measureText(goto_.query.substr(0, gc));
            addSolid(cx, oy + 4.f, cx + 1.f, oy + 24.f, 0.84f, 0.84f, 0.86f, 1.f);
            flushSolid();
        }
        fontAtlas().drawText("Goto: " + goto_.query, ox + 8, oy + 6, 0.8f, 0.8f, 0.8f, 1.f);
        const char* modeLabel = promptActive_ ? promptCaption_.c_str() : gotoMode_ == Symbols ? "Symbols" : gotoMode_ == Lines ? "Go to Line" : gotoMode_ == Words ? "Words" : gotoMode_ == ProjectSymbols ? "Project Symbols" : gotoMode_ == Builds ? "Build" : gotoMode_ == ColorSchemes ? "Color Scheme" : gotoMode_ == Snippets ? "Snippets" : gotoMode_ == PasteHistory ? "Paste History" : gotoMode_ == Encodings ? "Encoding" : gotoMode_ == Projects ? "Projects" : gotoMode_ == PackageFiles ? "Package Files" : gotoMode_ == SpellSuggest ? "Spelling" : gotoMode_ == Dictionaries ? "Dictionary" : "Files";
        float mlW = fontAtlas().measureText(modeLabel);
        fontAtlas().drawText(modeLabel, ox + ow - mlW - 12, oy + 6, UIC(0.45f, 0.45f, 0.5f), 1.f);
        for (int i = 0; i < (int)goto_.items.size() && i < 10; ++i) {
            float ib = (i == goto_.selected) ? 1.f : 0.7f;
            fontAtlas().drawText(goto_.items[i], ox + 8, oy + 30 + i * 22, ib, ib, ib, 1.f);
            if (i < (int)goto_.subtexts.size() && !goto_.subtexts[i].empty())
                fontAtlas().drawText(goto_.subtexts[i], ox + 200, oy + 30 + i * 22, UIC(0.4f, 0.4f, 0.45f), 1.f);
        }
    }
    if (commandPalette_.active) {
        float ow = std::max(260.f, std::min(560.f, fww - 48.f));
        float headerH = 38.f, rowH = 24.f;
        int total = (int)commandPalette_.results.size();
        int visible = std::min(12, total - commandPalette_.scroll);
        if (visible < 0) visible = 0;
        float oh = headerH + visible * rowH + 4.f;
        float ox = (fww - ow) / 2.f, oy = tbH + 36.f;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        ar(ox, oy, ox + ow, oy + oh, UIC(0.15f, 0.15f, 0.18f), 0.98f);
        ar(ox, oy, ox + ow, oy + headerH, UIC(0.12f, 0.12f, 0.14f), 1.f);
        int selectedRow = commandPalette_.selected - commandPalette_.scroll;
        if (selectedRow >= 0 && selectedRow < visible)
            ar(ox + 2.f, oy + headerH + selectedRow * rowH, ox + ow - 8.f, oy + headerH + (selectedRow + 1) * rowH, UIC(0.25f, 0.30f, 0.45f), 1.f);
        if (total > 12) {
            float trackX = ox + ow - 6.f;
            float listH = 12.f * rowH;
            float thumbH = std::max(20.f, listH * (12.f / (float)total));
            float maxScroll = (float)std::max(1, total - 12);
            float thumbY = oy + headerH + ((float)commandPalette_.scroll / maxScroll) * (listH - thumbH);
            ar(trackX, thumbY, trackX + 4.f, thumbY + thumbH, UIC(0.32f, 0.32f, 0.35f), 1.f);
        }
        flushSolid();
        fontAtlas().drawText(">", ox + 12.f, oy + 9.f, 0.70f, 0.72f, 0.78f, 1.f);
        fontAtlas().drawText("_", ox + 22.f, oy + 12.f, 0.70f, 0.72f, 0.78f, 1.f);
        size_t selectStart = std::min(commandPalette_.anchor, commandPalette_.cursor), selectEnd = std::max(commandPalette_.anchor, commandPalette_.cursor);
        float inputX = ox + 42.f, selectionX = inputX + fontAtlas().measureText(commandPalette_.query.substr(0, selectStart));
        float selectionW = fontAtlas().measureText(commandPalette_.query.substr(selectStart, selectEnd - selectStart));
        if (selectionW > 0.f) { addSolid(selectionX, oy + 6.f, selectionX + selectionW, oy + 29.f, 0.22f, 0.36f, 0.65f, 0.95f); flushSolid(); }
        fontAtlas().drawText(commandPalette_.query, inputX, oy + 8.f, 0.84f, 0.84f, 0.86f, 1.f);
        float cursorX = inputX + fontAtlas().measureText(commandPalette_.query.substr(0, commandPalette_.cursor));
        addSolid(cursorX, oy + 7.f, cursorX + 1.f, oy + 29.f, 0.84f, 0.84f, 0.86f, 1.f);
        flushSolid();
        std::string count = std::to_string(total) + " commands";
        float countW = fontAtlas().measureText(count);
        fontAtlas().drawText(count, ox + ow - countW - 14.f, oy + 8.f, UIC(0.46f, 0.46f, 0.50f), 1.f);
        int builtinCount = paletteBuiltinTotal();
        for (int row = 0; row < visible; ++row) {
            int resultIndex = commandPalette_.scroll + row;
            int idx = commandPalette_.results[resultIndex];
            float b = resultIndex == commandPalette_.selected ? 0.98f : 0.72f;
            const char* shortcut = idx < builtinCount ? paletteShortcutFor(idx) : "";
            std::string label = idx < builtinCount ? std::string(paletteLabelFor(idx)) : pluginCommands_[idx - builtinCount].caption;
            fontAtlas().drawText(label, ox + 12.f, oy + headerH + 4.f + row * rowH, b, b, b + 0.03f, 1.f);
            if (shortcut[0]) {
                float sw = fontAtlas().measureText(shortcut);
                fontAtlas().drawText(shortcut, ox + ow - sw - 16.f, oy + headerH + 4.f + row * rowH, 0.48f, 0.48f, 0.52f, 1.f);
            }
        }
    }
    if (pluginQuickPanel_.active) {
        bool rich = pluginQuickPanel_.rich;
        float mainW = rich ? std::max(360.f, std::min(600.f, fww - 96.f)) : std::max(260.f, std::min(560.f, fww - 48.f));
        float headerH = rich ? 42.f : 38.f, rowH = rich ? 66.f : 28.f;
        int maxRows = rich ? 4 : 12;
        int total = (int)pluginQuickPanel_.results.size();
        int visible = std::min(maxRows, total - pluginQuickPanel_.scroll);
        if (visible < 0) visible = 0;
        float mainH = headerH + visible * rowH + 4.f;
        float mainX = (fww - mainW) / 2.f;
        float mainY = titlebar_->height() + tabBarH_ + 36.f;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        if (rich) {
            ar(mainX + 4.f, mainY, mainX + mainW - 4.f, mainY + mainH, UIC(0.15f, 0.15f, 0.18f), 0.98f);
            ar(mainX, mainY + 4.f, mainX + mainW, mainY + mainH - 4.f, UIC(0.15f, 0.15f, 0.18f), 0.98f);
        } else ar(mainX, mainY, mainX + mainW, mainY + mainH, UIC(0.15f, 0.15f, 0.18f), 0.98f);
        int selectedRow = pluginQuickPanel_.selected - pluginQuickPanel_.scroll;
        if (selectedRow >= 0 && selectedRow < visible) {
            float selectedY = mainY + headerH + selectedRow * rowH;
            if (rich) ar(mainX + 4.f, selectedY + 1.f, mainX + mainW - 11.f, selectedY + rowH - 1.f, UIC(0.25f, 0.30f, 0.45f), 1.f);
            else ar(mainX + 2.f, selectedY, mainX + mainW - 8.f, selectedY + rowH, UIC(0.25f, 0.30f, 0.45f), 1.f);
        }
        if (total > maxRows) {
            float trackX = mainX + mainW - 6.f;
            float listH = maxRows * rowH;
            if (rich) ar(trackX - 1.f, mainY + headerH + 3.f, trackX + 4.f, mainY + headerH + listH - 3.f, UIC(0.12f, 0.12f, 0.14f), 1.f);
            float thumbH = std::max(20.f, listH * (maxRows / (float)total));
            float maxScroll = (float)std::max(1, total - maxRows);
            float thumbY = mainY + headerH + ((float)pluginQuickPanel_.scroll / maxScroll) * (listH - thumbH);
            ar(trackX, thumbY, trackX + 3.f, thumbY + thumbH, UIC(0.32f, 0.32f, 0.35f), 1.f);
        }
        flushSolid();
        if (rich) { addSolid(mainX + 14.f, mainY + 10.f, mainX + 35.f, mainY + 32.f, UIC(0.28f, 0.30f, 0.35f), 1.f); flushSolid(); }
        uiFontAtlas().drawText(">", rich ? mainX + 21.f : mainX + 12.f, mainY + (rich ? 12.f : 9.f), 0.86f, 0.88f, 0.93f, 1.f);
        {
            float qx = rich ? mainX + 43.f : mainX + 32.f, qy = mainY + (rich ? 12.f : 8.f);
            const std::string& qt = pluginQuickPanel_.query;
            size_t qc = std::min(pluginQuickPanel_.cur, qt.size()), qa = std::min(pluginQuickPanel_.anc, qt.size());
            if (qc != qa) {
                size_t a = std::min(qc, qa), b = std::max(qc, qa);
                float sx = qx + uiFontAtlas().measureText(qt.substr(0, a)), sw = uiFontAtlas().measureText(qt.substr(a, b - a));
                addSolid(sx, qy - 1.f, sx + sw, qy + 19.f, 0.22f, 0.36f, 0.65f, 0.95f);
            }
            float cx = qx + uiFontAtlas().measureText(qt.substr(0, qc));
            addSolid(cx, qy - 1.f, cx + 1.f, qy + 19.f, 0.88f, 0.89f, 0.92f, 1.f);
            flushSolid();
            uiFontAtlas().drawText(qt, qx, qy, 0.88f, 0.89f, 0.92f, 1.f);
        }
        glEnable(GL_SCISSOR_TEST);
        GLRenderer::scissor((int)mainX, wh - (int)(mainY + mainH), (int)mainW, (int)mainH);
        for (int row = 0; row < visible; ++row) {
            int idx = pluginQuickPanel_.scroll + row;
            float b = idx == pluginQuickPanel_.selected ? 0.98f : 0.72f;
            int itemIndex = pluginQuickPanel_.results[idx];
            float rowY = mainY + headerH + row * rowH;
            uiFontAtlas().drawText(pluginQuickPanel_.items[itemIndex], rich ? mainX + 16.f : mainX + 12.f, rowY + (rich ? 7.f : 5.f), b, b, b + 0.03f, 1.f);
            if (rich && itemIndex < (int)pluginQuickPanel_.details.size()) {
                const auto& details = pluginQuickPanel_.details[itemIndex];
                for (size_t detail = 0; detail < details.size() && detail < 2; ++detail) {
                    uiFontAtlas().drawTextItalic(details[detail], mainX + 16.f, rowY + 26.f + detail * 16.f, 0.85f, 0.53f, 0.57f, 0.65f, 1.f);
                }
                if (details.size() > 1 && itemIndex < (int)pluginQuickPanel_.linkTexts.size() && !pluginQuickPanel_.linkTexts[itemIndex].empty()) {
                    float linkX = mainX + 16.f + uiFontAtlas().measureText(details[1]) * 0.85f;
                    float linkY = rowY + 42.f;
                    uiFontAtlas().drawTextScaled(pluginQuickPanel_.linkTexts[itemIndex], linkX, linkY, 0.85f, 0.30f, 0.72f, 0.96f, 1.f);
                    float linkW = uiFontAtlas().measureText(pluginQuickPanel_.linkTexts[itemIndex]) * 0.85f;
                    addSolid(linkX, linkY + uiFontAtlas().lineHeight() * 0.85f - 1.f, linkX + linkW, linkY + uiFontAtlas().lineHeight() * 0.85f, 0.30f, 0.72f, 0.96f, 1.f);
                    flushSolid();
                }
            }
            if (rich && itemIndex < (int)pluginQuickPanel_.annotations.size() && !pluginQuickPanel_.annotations[itemIndex].empty()) {
                float annotationW = uiFontAtlas().measureText(pluginQuickPanel_.annotations[itemIndex]) * 0.85f;
                uiFontAtlas().drawTextScaled(pluginQuickPanel_.annotations[itemIndex], mainX + mainW - annotationW - 14.f, rowY + 8.f, 0.85f, 0.48f, 0.52f, 0.60f, 1.f);
            }
        }
        glDisable(GL_SCISSOR_TEST);
    }
    if (pluginInputPanel_.active) {
        float mainW = std::max(320.f, std::min(620.f, fww - 48.f));
        float mainH = 84.f;
        float mainX = (fww - mainW) / 2.f;
        float mainY = titlebar_->height() + tabBarH_ + 36.f;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        ar(mainX, mainY, mainX + mainW, mainY + mainH, UIC(0.15f, 0.15f, 0.18f), 0.98f);
        ar(mainX + 10.f, mainY + 42.f, mainX + mainW - 10.f, mainY + 68.f, UIC(0.10f, 0.11f, 0.14f), 1.f);
        flushSolid();
        std::string caption = pluginInputPanel_.caption.empty() ? "Input:" : pluginInputPanel_.caption;
        fontAtlas().drawText(caption, mainX + 12.f, mainY + 14.f, 0.88f, 0.88f, 0.90f, 1.f);
        glEnable(GL_SCISSOR_TEST);
        GLRenderer::scissor((int)(mainX + 12.f), wh - (int)(mainY + 68.f), (int)(mainW - 24.f), 26);
        {
            const std::string& it = pluginInputPanel_.text;
            size_t ic = std::min(pluginInputPanel_.cur, it.size()), ia = std::min(pluginInputPanel_.anc, it.size());
            if (ic != ia) {
                size_t a = std::min(ic, ia), b = std::max(ic, ia);
                float sx = mainX + 16.f + fontAtlas().measureText(it.substr(0, a)), sw = fontAtlas().measureText(it.substr(a, b - a));
                addSolid(sx, mainY + 46.f, sx + sw, mainY + 66.f, 0.22f, 0.36f, 0.65f, 0.95f);
                flushSolid();
            }
            fontAtlas().drawText(it, mainX + 16.f, mainY + 48.f, 0.94f, 0.94f, 0.96f, 1.f);
            float tw = fontAtlas().measureText(it.substr(0, ic));
            uint32_t blink = (SDL_GetTicks() / 500) % 2;
            if (!blink) fontAtlas().drawText("|", mainX + 16.f + tw, mainY + 48.f, accentColor_.r, accentColor_.g, accentColor_.b, 1.f);
        }
        glDisable(GL_SCISSOR_TEST);
    }
    // autocomplete popup
    if (acActive_ && !acItems_.empty() && !deferPopupDraw_) {
        size_t cur = selections_[0].cursor, ls = lineStart(cur);
        float cx = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, cur-ls));
        size_t cl = lineOfPos(cur);
        float cy = textOriginY + cl * lineStep - scrollY_ + fontAtlas().ascent() - fontAtlas().descent() + 4.f;
        float acW = 220.f, itemH = 22.f, acH = acItems_.size() * itemH + 4.f;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            addSolid(x0, y0, x1, y1, r, g, b, a);
        };
        ar(cx, cy, cx + acW, cy + acH, UIC(0.17f, 0.19f, 0.23f), 0.98f);
        if (acSelected_ >= 0 && acSelected_ < (int)acItems_.size())
            ar(cx + 2, cy + 2 + acSelected_ * itemH, cx + acW - 2, cy + 2 + (acSelected_ + 1) * itemH, UIC(0.24f, 0.27f, 0.32f), 1.f);
        flushSolid();
        for (int i = 0; i < (int)acItems_.size(); ++i) {
            float b = (i == acSelected_) ? 1.f : 0.7f;
            fontAtlas().drawText(acItems_[i], cx + 8, cy + 4 + i * itemH, b, b, b, 1.f);
        }
    }

    if (statusPopup_ != StatusPopup::None && !deferPopupDraw_) {
        int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
        // compute popup width from content
        float maxTextW = 100.f;
        if (statusPopup_ == StatusPopup::Indent) {
            const char* indentItems[] = {"Indent Using Spaces","Indent Using Tabs","Tab Width: 2","Tab Width: 4","Tab Width: 8","Convert Indentation to Spaces","Convert Indentation to Tabs","Detect Indentation"};
            for (auto* item : indentItems) { float w=fontAtlas().measureText(item)+48.f; if(w>maxTextW) maxTextW=w; }
            float w=fontAtlas().measureText("Convert Indentation to Spaces")+32.f; if(w>maxTextW) maxTextW=w;
        } else {
            for (int i = 0; i < syntaxLangCount; ++i) { float w=fontAtlas().measureText(syntaxLanguages[i])+32.f; if(w>maxTextW) maxTextW=w; }
        }
        float popW = maxTextW, popH = itemCount * 24.f + 4.f;
        std::vector<float> pv;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            pv.insert(pv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        ar(popupX_, popupY_, popupX_ + popW, popupY_ + popH, UIC(0.18f, 0.18f, 0.21f), 0.98f);
        ar(popupX_, popupY_, popupX_ + popW, popupY_ + 1, UIC(0.3f, 0.3f, 0.35f), 1.f);
        if (popupSelected_ >= 0 && popupSelected_ < itemCount)
            ar(popupX_ + 2, popupY_ + 2 + popupSelected_ * 24.f, popupX_ + popW - 2, popupY_ + 2 + (popupSelected_ + 1) * 24.f, UIC(0.25f, 0.30f, 0.45f), 1.f);
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo()); glBufferData(GL_ARRAY_BUFFER, pv.size()*sizeof(float), pv.data(), GL_DYNAMIC_DRAW); glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(pv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
        glEnable(GL_SCISSOR_TEST);
        GLRenderer::scissor((int)popupX_, wh - (int)(popupY_ + popH + 2), (int)popW + 2, (int)popH + 2);
        if (statusPopup_ == StatusPopup::Indent) {
            const char* indentItems[] = {"Indent Using Spaces","Indent Using Tabs","Tab Width: 2","Tab Width: 4","Tab Width: 8","Convert Indentation to Spaces","Convert Indentation to Tabs","Detect Indentation"};
            for (int i = 0; i < itemCount; ++i) {
                bool active = (i == 0 && !useTabs_) || (i == 1 && useTabs_) || (i == 2 && tabSize_ == 2) || (i == 3 && tabSize_ == 4) || (i == 4 && tabSize_ == 8);
                if (active) fontAtlas().drawText("\xe2\x80\xa2", popupX_ + 8, popupY_ + 6 + i * 24.f, 0.9f, 0.9f, 1.f, 1.f);
                float b = active ? 0.9f : 0.7f;
                fontAtlas().drawText(indentItems[i], popupX_ + 24, popupY_ + 6 + i * 24.f, b, b, active ? 1.f : 0.75f, 1.f);
            }
        } else {
            for (int row = 0; row < itemCount; ++row) {
                int i = popupScroll_ + row;
                if (i >= syntaxLangCount) break;
                float b = (syntax_->languageName() == syntaxLanguages[i]) ? 1.f : 0.7f;
                if (syntax_->languageName() == syntaxLanguages[i])
                    fontAtlas().drawText("\xe2\x80\xa2", popupX_ + 8, popupY_ + 6 + row * 24.f, 0.9f, 0.9f, 1.f, 1.f);
                fontAtlas().drawText(syntaxLanguages[i], popupX_ + 24, popupY_ + 6 + row * 24.f, b, b, b, 1.f);
            }
        }
        glDisable(GL_SCISSOR_TEST);
    }

    if (titlebar_->isMenuOpen() && deferPopupDraw_) titlebar_->deferMenuDraw();
    titlebar_->appendSolidRects(solidVerts_);
    flushSolid();
    titlebar_->drawForeground(uiFontAtlas());
    drawDialogs(fww, fwh);
    if (closeConfirmOpen_) {
        std::string name = closeConfirmIndex_ < tabs_.size() ? tabs_[closeConfirmIndex_].fileName : openFile_;
        CloseConfirmLayout dlg = makeCloseConfirmLayout(fontAtlas(), fww, fwh, name);
        std::vector<float> mv;
        auto ar = [&](float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            mv.insert(mv.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        ar(dlg.mx, dlg.my, dlg.mx + dlg.mw, dlg.my + dlg.mh, UIC(0.17f, 0.17f, 0.20f), 0.98f);
        ar(dlg.mx, dlg.my, dlg.mx + dlg.mw, dlg.my + 1.f, UIC(0.35f, 0.35f, 0.40f), 1.f);
        ar(dlg.saveX, dlg.by, dlg.saveX + dlg.saveW, dlg.by + dlg.bh, UIC(0.24f, 0.28f, 0.34f), 1.f);
        ar(dlg.dontSaveX, dlg.by, dlg.dontSaveX + dlg.dontSaveW, dlg.by + dlg.bh, UIC(0.24f, 0.28f, 0.34f), 1.f);
        ar(dlg.cancelX, dlg.by, dlg.cancelX + dlg.cancelW, dlg.by + dlg.bh, UIC(0.24f, 0.28f, 0.34f), 1.f);
        GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, mv.size()*sizeof(float), mv.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(mv.size()/8)); glBindVertexArray(0); GLRenderer::setDrawMode(0);
        std::string prompt = fitText(fontAtlas(), "Save changes to " + name + " before closing?", dlg.mw - 44.f);
        fontAtlas().drawText(prompt, dlg.mx + 22.f, dlg.my + 28.f, 0.86f, 0.86f, 0.88f, 1.f);
        auto drawCenteredButtonText = [&](const std::string& label, float x, float w) {
            float textW = fontAtlas().measureText(label);
            fontAtlas().drawText(label, x + (w - textW) * 0.5f, dlg.by + 6.f, 0.82f, 0.82f, 0.86f, 1.f);
        };
        drawCenteredButtonText("Save", dlg.saveX, dlg.saveW);
        drawCenteredButtonText("Don't Save", dlg.dontSaveX, dlg.dontSaveW);
        drawCenteredButtonText("Cancel", dlg.cancelX, dlg.cancelW);
    }
    if (debugFpsVisible_) {
        float ms = fpsSmoothedMs_ > 0.f ? fpsSmoothedMs_ : 0.f;
        float fps = ms > 0.f ? 1000.f / ms : 0.f;
        char fpsBuf[64];
        snprintf(fpsBuf, sizeof(fpsBuf), "FPS %.0f  %.1f ms", fps, ms);
        float pad = 6.f;
        float w = fontAtlas().measureText(fpsBuf) + pad * 2.f;
        float x = fww - w - 10.f;
        float fpsY = titlebar_->height() + tabBarH_ + 8.f;
        addSolid(x, fpsY, x + w, fpsY + 22.f, UIC(0.05f, 0.05f, 0.06f), 0.82f);
        flushSolid();
        fontAtlas().drawText(fpsBuf, x + pad, fpsY + 4.f, 0.75f, 0.95f, 0.75f, 1.f);
    }
    GLRenderer::endFrame();
    SDL_GL_SwapWindow(window_);
    // render overflow popups to a separate native-shaped window where the platform supports it.
    if (externalPopupWindow && tabDragging_ && tabDragIndex_ < tabs_.size()) {
        std::string label = tabs_[tabDragIndex_].fileName.empty() ? "untitled" : tabs_[tabDragIndex_].fileName;
        float textW = fontAtlas().measureText(label);
        int ghostW = static_cast<int>(std::ceil(std::clamp(textW + 52.f, 124.f, 320.f)));
        int ghostH = static_cast<int>(tabBarH_);
        int globalX = 0, globalY = 0;
        SDL_GetGlobalMouseState(&globalX, &globalY);
        renderPopupToWindow(globalX - ghostW / 2, globalY - ghostH / 2, ghostW, ghostH);
        clearPopupWindowShape();

        auto drawRect = [](std::vector<float>& verts, float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            verts.insert(verts.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        auto flush = [](std::vector<float>& verts) {
            if (verts.empty()) return;
            GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
            glBufferData(GL_ARRAY_BUFFER, verts.size()*sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
            glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(verts.size()/8));
            glBindVertexArray(0); GLRenderer::setDrawMode(0); verts.clear();
        };

        std::vector<float> gv;
        drawRect(gv, 0.f, 0.f, static_cast<float>(ghostW), static_cast<float>(ghostH), UIC(0.18f, 0.18f, 0.21f), 0.98f);
        drawRect(gv, 0.f, static_cast<float>(ghostH) - 2.f, static_cast<float>(ghostW), static_cast<float>(ghostH), 0.28f, 0.78f, 0.74f, 1.f);
        if (tabs_[tabDragIndex_].dirty)
            drawRect(gv, static_cast<float>(ghostW) - 20.f, 13.f, static_cast<float>(ghostW) - 14.f, 19.f, 0.85f, 0.66f, 0.22f, 1.f);
        flush(gv);
        fontAtlas().drawTextClipped(label, 12.f, 8.f, 10.f, static_cast<float>(ghostW) - 36.f, 0.88f, 0.88f, 0.90f, 1.f);

        GLRenderer::endFrame();
        SDL_GL_SwapWindow(popupWin_);
        SDL_GL_MakeCurrent(window_, glContext_);
        resizeRendererForWindow(window_);
        return;
    }
    bool hasPopup = false;
    float mainX = 0.f, mainY = 0.f, mainW = 0.f, mainH = 0.f;
    enum class PopupKind { None, Menu, TabDropdown, TabContext, SidebarContext, EditorContext, Status, Autocomplete } popupKind = PopupKind::None;
    if (titlebar_->isMenuOpen()) {
        titlebar_->getMenuPopupBounds(uiFontAtlas(), mainX, mainY, mainW, mainH);
        popupKind = PopupKind::Menu; hasPopup = true;
    } else if (tabDropdownOpen_) {
        mainX = tabChevronX_; mainY = titlebar_->height() + tabBarH_;
        mainW = 260.f; mainH = static_cast<float>(tabs_.size()) * 24.f + 4.f;
        popupKind = PopupKind::TabDropdown; hasPopup = true;
    } else if (tabContextOpen_) {
        mainX = tabContextX_; mainY = tabContextY_;
        int itemCount = tabContextIndex_ != activeTab_ ? 14 : 13;
        mainW = tabContextMenuWidth(fontAtlas()); mainH = 4.f + itemCount * 24.f;
        popupKind = PopupKind::TabContext; hasPopup = true;
    } else if (editorContextOpen_) {
        mainX = editorContextX_; mainY = editorContextY_;
        mainW = 260.f; mainH = 4.f + editorContextItems_.size() * 24.f;
        popupKind = PopupKind::EditorContext; hasPopup = true;
    } else if (sidebarContextOpen_) {
        mainX = sidebarContextX_; mainY = sidebarContextY_;
        mainW = 260.f; mainH = 4.f + sidebarContextItems_.size() * 24.f;
        popupKind = PopupKind::SidebarContext; hasPopup = true;
    } else if (statusPopup_ != StatusPopup::None) {
        int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
        float maxTextW = 100.f;
        if (statusPopup_ == StatusPopup::Indent) {
            const char* indentItems[] = {"Indent Using Spaces","Indent Using Tabs","Tab Width: 2","Tab Width: 4","Tab Width: 8","Convert Indentation to Spaces","Convert Indentation to Tabs","Detect Indentation"};
            for (auto* item : indentItems) maxTextW = std::max(maxTextW, fontAtlas().measureText(item) + 48.f);
        } else {
            for (int i = 0; i < syntaxLangCount; ++i) maxTextW = std::max(maxTextW, fontAtlas().measureText(syntaxLanguages[i]) + 32.f);
        }
        mainX = popupX_; mainY = popupY_; mainW = maxTextW; mainH = itemCount * 24.f + 4.f;
        popupKind = PopupKind::Status; hasPopup = true;
    } else if (acActive_ && !acItems_.empty()) {
        size_t cur = selections_[0].cursor, ls = lineStart(cur);
        size_t cl = lineOfPos(cur);
        mainX = drawTextX + fontAtlas().measureText(std::string_view(textBuffer.data()+ls, cur-ls));
        mainY = textOriginY + cl * lineStep - scrollY_ + fontAtlas().ascent() - fontAtlas().descent() + 4.f;
        mainW = 220.f; mainH = static_cast<float>(acItems_.size()) * 22.f + 4.f;
        popupKind = PopupKind::Autocomplete; hasPopup = true;
    }
    if (externalPopupWindow && hasPopup && mainW > 1.f && mainH > 1.f) {
        int winX = 0, winY = 0; SDL_GetWindowPosition(window_, &winX, &winY);
        popupMainX_ = mainX; popupMainY_ = mainY; popupMainW_ = mainW; popupMainH_ = mainH;
        renderPopupToWindow(winX + static_cast<int>(mainX), winY + static_cast<int>(mainY), static_cast<int>(mainW), static_cast<int>(mainH));
        if (popupKind == PopupKind::Menu) shapePopupWindowForMenu();
        else clearPopupWindowShape();
        auto drawRect = [](std::vector<float>& verts, float x0,float y0,float x1,float y1,float r,float g,float b,float a) {
            verts.insert(verts.end(),{x0,y0,0,0,r,g,b,a, x0,y1,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x0,y0,0,0,r,g,b,a, x1,y1,0,0,r,g,b,a, x1,y0,0,0,r,g,b,a});
        };
        auto flush = [](std::vector<float>& verts) {
            if (verts.empty()) return;
            GLRenderer::setDrawMode(2); glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
            glBufferData(GL_ARRAY_BUFFER, verts.size()*sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
            glBindTexture(GL_TEXTURE_2D, 0); glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(verts.size()/8));
            glBindVertexArray(0); GLRenderer::setDrawMode(0); verts.clear();
        };
        if (popupKind == PopupKind::Menu) {
            titlebar_->drawMenuPopup(uiFontAtlas(), mainX, mainY);
        } else if (popupKind == PopupKind::TabDropdown) {
            std::vector<float> pv;
            float itemH = 24.f;
            drawRect(pv, 0, 0, mainW, mainH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
            if (tabDropdownHover_ >= 0 && tabDropdownHover_ < (int)tabs_.size())
                drawRect(pv, 2, 2 + tabDropdownHover_ * itemH, mainW - 2, 2 + (tabDropdownHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
            flush(pv);
            for (size_t i = 0; i < tabs_.size(); ++i) {
                std::string label = tabs_[i].fileName.empty() ? "untitled" : tabs_[i].fileName;
                if (tabs_[i].dirty) label += "\xe2\x80\xa2";
                float b = i == activeTab_ ? 0.95f : 0.70f;
                fontAtlas().drawText(label, 10.f, 6.f + i * itemH, b, b, b + 0.03f, 1.f);
            }
        } else if (popupKind == PopupKind::TabContext) {
            std::vector<float> cv; float itemH = 24.f;
            int itemCount = tabContextIndex_ != activeTab_ ? 14 : 13;
            drawRect(cv, 0, 0, mainW, mainH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
            for (int i = 0; i < itemCount; ++i) if (!kTabContextItems[i][0]) drawRect(cv, 8.f, 13.f + i * itemH, mainW - 8.f, 14.f + i * itemH, UIC(0.3f, 0.3f, 0.33f), 1.f);
            if (tabContextHover_ >= 0 && tabContextHover_ < itemCount && kTabContextItems[tabContextHover_][0]) drawRect(cv, 2, 2 + tabContextHover_ * itemH, mainW - 2, 2 + (tabContextHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
            flush(cv);
            for (int i = 0; i < itemCount; ++i) if (kTabContextItems[i][0]) {
                bool greyed = (i == 2 && tabContextIndex_ >= tabs_.size() - 1) || (i == 3 && tabContextIndex_ == 0);
                float a = greyed ? 0.4f : 1.f;
                fontAtlas().drawText(kTabContextItems[i], 10.f, 6.f + i * itemH, 0.78f * a, 0.78f * a, 0.82f * a, a);
            }
        } else if (popupKind == PopupKind::SidebarContext) {
            std::vector<float> cv; float itemH = 24.f;
            drawRect(cv, 0, 0, mainW, mainH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
            for (int i = 0; i < (int)sidebarContextItems_.size(); ++i) {
                if (sidebarContextItems_[i].separator) drawRect(cv, 8.f, 13.f + i * itemH, mainW - 8.f, 14.f + i * itemH, UIC(0.3f, 0.3f, 0.33f), 1.f);
            }
            if (sidebarContextHover_ >= 0 && sidebarContextHover_ < (int)sidebarContextItems_.size())
                drawRect(cv, 2, 2 + sidebarContextHover_ * itemH, mainW - 2, 2 + (sidebarContextHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
            flush(cv);
            for (int i = 0; i < (int)sidebarContextItems_.size(); ++i)
                if (!sidebarContextItems_[i].separator) fontAtlas().drawText(sidebarContextItems_[i].label, 10.f, 6.f + i * itemH, 0.78f, 0.78f, 0.82f, 1.f);
        } else if (popupKind == PopupKind::EditorContext) {
            std::vector<float> cv; float itemH = 24.f;
            drawRect(cv, 0, 0, mainW, mainH, UIC(0.17f, 0.17f, 0.20f), 0.98f);
            for (int i = 0; i < (int)editorContextItems_.size(); ++i)
                if (editorContextItems_[i].separator) drawRect(cv, 8.f, 13.f + i * itemH, mainW - 8.f, 14.f + i * itemH, UIC(0.3f, 0.3f, 0.33f), 1.f);
            if (editorContextHover_ >= 0 && editorContextHover_ < (int)editorContextItems_.size())
                drawRect(cv, 2, 2 + editorContextHover_ * itemH, mainW - 2, 2 + (editorContextHover_ + 1) * itemH, UIC(0.25f, 0.30f, 0.45f), 1.f);
            flush(cv);
            for (int i = 0; i < (int)editorContextItems_.size(); ++i)
                if (!editorContextItems_[i].separator) fontAtlas().drawText(editorContextItems_[i].label, 10.f, 6.f + i * itemH, 0.78f, 0.78f, 0.82f, 1.f);
        } else if (popupKind == PopupKind::Status) {
            int itemCount = (statusPopup_ == StatusPopup::Indent) ? 8 : std::min(syntaxLangCount, 18);
            std::vector<float> pv;
            drawRect(pv, 0, 0, mainW, mainH, UIC(0.18f, 0.18f, 0.21f), 0.98f);
            drawRect(pv, 0, 0, mainW, 1, UIC(0.3f, 0.3f, 0.35f), 1.f);
            if (popupSelected_ >= 0 && popupSelected_ < itemCount)
                drawRect(pv, 2, 2 + popupSelected_ * 24.f, mainW - 2, 2 + (popupSelected_ + 1) * 24.f, UIC(0.25f, 0.30f, 0.45f), 1.f);
            flush(pv);
            if (statusPopup_ == StatusPopup::Indent) {
                const char* indentItems[] = {"Indent Using Spaces","Indent Using Tabs","Tab Width: 2","Tab Width: 4","Tab Width: 8","Convert Indentation to Spaces","Convert Indentation to Tabs","Detect Indentation"};
                for (int i = 0; i < itemCount; ++i) {
                    bool active = (i == 0 && !useTabs_) || (i == 1 && useTabs_) || (i == 2 && tabSize_ == 2) || (i == 3 && tabSize_ == 4) || (i == 4 && tabSize_ == 8);
                    if (active) fontAtlas().drawText("\xe2\x80\xa2", 8.f, 6.f + i * 24.f, 0.9f, 0.9f, 1.f, 1.f);
                    float b = active ? 0.9f : 0.7f;
                    fontAtlas().drawText(indentItems[i], 24.f, 6.f + i * 24.f, b, b, active ? 1.f : 0.75f, 1.f);
                }
            } else {
                for (int row = 0; row < itemCount; ++row) {
                    int i = popupScroll_ + row;
                    if (i >= syntaxLangCount) break;
                    float b = (syntax_->languageName() == syntaxLanguages[i]) ? 1.f : 0.7f;
                    if (syntax_->languageName() == syntaxLanguages[i]) fontAtlas().drawText("\xe2\x80\xa2", 8.f, 6.f + row * 24.f, 0.9f, 0.9f, 1.f, 1.f);
                    fontAtlas().drawText(syntaxLanguages[i], 24.f, 6.f + row * 24.f, b, b, b, 1.f);
                }
            }
        } else if (popupKind == PopupKind::Autocomplete) {
            std::vector<float> av; float itemH = 22.f;
            drawRect(av, 0, 0, mainW, mainH, UIC(0.17f, 0.19f, 0.23f), 0.98f);
            if (acSelected_ >= 0 && acSelected_ < (int)acItems_.size())
                drawRect(av, 2, 2 + acSelected_ * itemH, mainW - 2, 2 + (acSelected_ + 1) * itemH, UIC(0.24f, 0.27f, 0.32f), 1.f);
            flush(av);
            for (int i = 0; i < (int)acItems_.size(); ++i) {
                float b = (i == acSelected_) ? 1.f : 0.7f;
                fontAtlas().drawText(acItems_[i], 8.f, 4.f + i * itemH, b, b, b, 1.f);
            }
        }
        GLRenderer::endFrame();
        SDL_GL_SwapWindow(popupWin_);
        SDL_GL_MakeCurrent(window_, glContext_);
        resizeRendererForWindow(window_);
    }
    if (popupWin_ && (!externalPopupWindow || !hasPopup)) hidePopupWindow();
}

void Application::shutdown() {
    if (pluginStartFuture_.valid()) pluginStartFuture_.wait();
    bool idleSpare = warmIdle_;
    removeWarmFiles();
    saveSession(true);
    saveRecentFiles();
    if (window_ && !idleSpare) {
        int x = 0, y = 0, w = 0, h = 0;
        SDL_GetWindowPosition(window_, &x, &y); SDL_GetWindowSize(window_, &w, &h);
        if (borderlessMaximized_) { x = restoreWindowX_; y = restoreWindowY_; w = restoreWindowW_; h = restoreWindowH_; }
        if (w >= 400 && h >= 300) { auto& settings = SettingsManager::instance(); settings.set("window_x", x); settings.set("window_y", y); settings.set("window_width", w); settings.set("window_height", h); settings.save(); }
    }
    sidebarWatchRunning_ = false;
    if (popupWin_) { SDL_DestroyWindow(popupWin_); popupWin_ = nullptr; }
#ifdef _WIN32
    if (nativeWindowHandle_) RemovePropA(reinterpret_cast<HWND>(nativeWindowHandle_), MorenoWindowPropName);
#endif
    delete syntax_; delete statusbar_; delete minimap_; delete gutter_; delete titlebar_;
    if (sidebarResizeCursor_) { SDL_FreeCursor(sidebarResizeCursor_); sidebarResizeCursor_ = nullptr; }
    if (textCursor_) { SDL_FreeCursor(textCursor_); textCursor_ = nullptr; }
    fontAtlas().destroy(); uiFontAtlas().destroy(); GLRenderer::destroy();
    SDL_StopTextInput(); SDL_GL_DeleteContext(glContext_); SDL_DestroyWindow(window_); SDL_Quit();
    if (!idleSpare) {
        PluginHostPaths pluginPaths{paths_.exeDir, paths_.dataDir, paths_.packagesDir, paths_.installedPackagesDir, paths_.cacheDir, paths_.libDir};
        PluginHost::stop(pluginPaths);
    }
}

int main(int argc, char** argv) { return Application::instance().run(argc, argv); }

// A second atlas of the editor font in bold, for scheme rules with font_style "bold". Rebuilt when the size changes.
FontAtlas& Application::boldFontAtlas() {
    static FontAtlas atlas;
    float scale = getWindowBackingScale(window_);
    if (boldAtlasSize_ != fontSize_ || boldAtlasScale_ != scale) {
        atlas.destroy();
        atlas.setKeepRegularAdvance(true);
        std::string path = findMonospaceFont();
        if (path.empty() || !atlas.init(path, fontSize_, scale, true)) { boldAtlasSize_ = 0; return fontAtlas(); }
        boldAtlasSize_ = fontSize_; boldAtlasScale_ = scale;
    }
    return atlas;
}

void Application::changeFontSize(int delta) {
    int next = std::clamp(fontSize_ + delta, 8, 48);
    if (next == fontSize_) return;
    std::string fontPath = findMonospaceFont();
    if (fontPath.empty()) return;
    size_t cursorLine = selections_.empty() ? 0 : lineOfPos(selections_[0].cursor);
    float cursorOffset = cursorLine * fontAtlas().lineHeight() - scrollY_;
    fontAtlas().destroy();
    if (!fontAtlas().init(fontPath, next, getWindowBackingScale(window_), fontBold_)) return;
    fontSize_ = next;
    scrollY_ = std::max(0.f, cursorLine * fontAtlas().lineHeight() - cursorOffset);
    maxLineWidthDirty_ = true;
    visualLines_.clear();
    auto& settings = SettingsManager::instance();
    settings.set("font_size", fontSize_);
    settings.save();
}

void Application::resetFontSize() { changeFontSize(16 - fontSize_); }
