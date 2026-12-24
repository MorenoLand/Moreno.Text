// Workspaces: a file holding the open tabs, their unsaved text, and the open folders or project.
#include "Core/Application.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

void pushRecentProject(const std::string& path);

void Application::openWorkspace(const std::string& path) {
    nlohmann::json data;
    { std::ifstream in(path, std::ios::binary); if (in) data = nlohmann::json::parse(in, nullptr, false); }
    if (!data.is_object() || !data.contains("tabs")) { pluginStatusText_ = "Couldn't read the workspace file"; pluginStatusUntil_ = SDL_GetTicks() + 3000; return; }
    saveSession(true);
    std::vector<TabBuffer> kept;   // unsaved text that no workspace file holds comes along
    if (workspaceFile_.empty()) for (const TabBuffer& tab : tabs_) if (!tab.pluginOwned && !tab.preview && (tab.dirty || tab.filePath.empty()) && !tab.text.empty()) kept.push_back(tab);
    sidebarRoot_.clear(); sidebarTree_ = {}; extraFolders_.clear(); projectFile_.clear(); editorGroups_.clear(); activeGroup_ = 0; selectedTabs_.clear();
    if (!applySession(data)) { tabs_.clear(); activeTab_ = 0; newBuffer(); }
    saveCurrentTab();
    for (TabBuffer& tab : kept) tabs_.push_back(std::move(tab));
    workspaceFile_ = path;
    pushRecentProject(path);
    saveSession(true);
    pluginStatusText_ = "Workspace: " + fs::path(path).stem().string();
    pluginStatusUntil_ = SDL_GetTicks() + 3000;
}

void Application::saveWorkspaceTo(const std::string& path) {
    workspaceFile_ = path;
    saveSession(true);
    pushRecentProject(path);
    pluginStatusText_ = "Saved workspace: " + fs::path(path).stem().string();
    pluginStatusUntil_ = SDL_GetTicks() + 3000;
}

void Application::closeWorkspace() {
    if (workspaceFile_.empty()) return;
    saveSession(true);
    workspaceFile_.clear();
    saveSession(true);
}

void Application::workspaceDialog(bool save) {
#ifdef _WIN32
    closeAllPopups();
    inOsDialog_ = true;
    char name[MAX_PATH] = {};
    OPENFILENAMEA dialog = {};
    dialog.lStructSize = sizeof(dialog);
    dialog.lpstrFilter = "Workspaces\0*.moreno-workspace\0All Files\0*.*\0";
    dialog.lpstrFile = name; dialog.nMaxFile = MAX_PATH; dialog.lpstrDefExt = "moreno-workspace";
    dialog.Flags = save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST;
    const bool picked = save ? GetSaveFileNameA(&dialog) != 0 : GetOpenFileNameA(&dialog) != 0;
    inOsDialog_ = false;
    if (picked) { if (save) saveWorkspaceTo(name); else openWorkspace(name); }
#else
    openPrompt(save ? "Save workspace as" : "Open workspace", workspaceFile_, [this, save](const std::string& path) { if (save) saveWorkspaceTo(path); else openWorkspace(path); });
#endif
}
