// Keeps the symbol index of the open folders current, shows how far it is, and answers Goto Symbol in Project and
// Goto Definition from it.
#include "Core/Application.h"
#include "Core/SymbolIndex.h"
#include "Settings/SettingsManager.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cctype>
#include <cstdio>

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

namespace {

std::string lowered(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string grouped(size_t value) {
    std::string digits = std::to_string(value);
    for (size_t at = digits.size(); at > 3; at -= 3) digits.insert(at - 3, ",");
    return digits;
}

std::string counted(size_t value, const char* noun) { return grouped(value) + " " + noun + (value == 1 ? "" : "s"); }

}  // namespace

std::string Application::indexKey() {
    std::string key;
    for (auto& root : projectRoots()) key += root + "|";
    return key;
}

void Application::startIndexing() {
    const std::string key = indexKey();
    if (key.empty() || (indexJob_ && indexJob_->key == key)) return;
    std::vector<std::pair<std::string, ExcludeRules>> folders;
    for (auto& root : projectRoots()) folders.emplace_back(root, excludeRulesFor(root));
    indexStale_ = false;
    indexJob_.reset();
    indexJob_ = startIndexJob(key, std::move(folders), symbolIndex_);
}

// Once per tick: takes a finished index over and starts the next run when the folders or their files changed.
void Application::pollIndexing() {
    const std::string key = indexKey();
    if (key.empty()) { indexJob_.reset(); symbolIndex_.reset(); return; }
    if (indexJob_ && indexJob_->key != key) indexJob_.reset();
    const bool shown = goto_.active && !promptActive_ && (gotoMode_ == IndexStatus || (gotoMode_ == ProjectSymbols && !symbolIndex_));
    if (indexJob_ && indexJob_->finished) {
        const bool symbolsShown = goto_.active && !promptActive_ && gotoMode_ == ProjectSymbols;
        symbolIndex_ = indexJob_->result;
        indexJob_.reset();
        indexedAt_ = SDL_GetTicks();
        if (shown || symbolsShown) refreshGotoRows();
        settleDefinition();
    } else if (indexJob_ && shown) refreshGotoRows();
    const bool covered = symbolIndex_ && symbolIndex_->key == key;
    if (!indexJob_ && (!covered || (indexStale_ && SDL_GetTicks() - indexedAt_ > 10000)) && SettingsManager::instance().get<bool>("index_files", true)) startIndexing();
}

// How far a run is, for the status bar. Runs that end right away are never shown.
bool Application::indexProgress(std::string& text, float& part) const {
    if (!indexJob_ || std::chrono::steady_clock::now() - indexJob_->startedAt < std::chrono::milliseconds(400)) return false;
    const size_t total = indexJob_->total, done = std::min<size_t>(indexJob_->done, total);
    text = total ? "Indexing " + grouped(done) + " of " + grouped(total) : "Indexing";
    part = total ? static_cast<float>(done) / static_cast<float>(total) : 0.f;
    return true;
}

void Application::refreshGotoRows() {
    const int selected = goto_.selected;
    updateGotoResults();
    if (!goto_.items.empty()) goto_.selected = std::clamp(selected, 0, static_cast<int>(goto_.items.size()) - 1);
}

void Application::openIndexStatus() { openGotoWithPrefix("<"); }

void Application::updateIndexStatusResults() {
    auto row = [&](const std::string& label, const std::string& detail, const char* action = "") { goto_.items.push_back(label); goto_.subtexts.push_back(detail); goto_.data.push_back(action); };
    if (indexKey().empty()) { row("No folder is open", ""); return; }
    const SymbolIndex* index = symbolIndex_ && symbolIndex_->key == indexKey() ? symbolIndex_.get() : nullptr;
    if (indexJob_) {
        const size_t total = indexJob_->total;
        row("Indexing", total ? grouped(std::min<size_t>(indexJob_->done, total)) + " of " + counted(total, "file") : "listing files");
    } else row(index ? "Up to date" : "Not indexed", index ? counted(index->files.size(), "file") + ", " + counted(index->symbolCount, "symbol") : "");
    if (index) {
        char seconds[32];
        std::snprintf(seconds, sizeof(seconds), "%.1f s", index->seconds);
        row("Last run", index->finishedAt + ", " + counted(index->filesRead, "file") + " read in " + seconds);
        for (const auto& folder : index->folders) row(fs::path(folder.path).filename().empty() ? folder.path : fs::path(folder.path).filename().string(), counted(folder.files, "file") + ", " + counted(folder.symbols, "symbol"));
        if (index->full) row("File limit reached", "the rest of the files are left out");
    }
    if (!SettingsManager::instance().get<bool>("index_files", true)) row("Automatic indexing is off", "index_files");
    if (!indexJob_) row("Index Again", "reads every file", "again");
}

void Application::chooseIndexStatusRow() {
    if (goto_.selected < 0 || goto_.selected >= static_cast<int>(goto_.data.size()) || goto_.data[goto_.selected] != "again") return;
    symbolIndex_.reset();
    startIndexing();
    updateGotoResults();
}

void Application::updateProjectSymbolResults(const std::string& pattern) {
    if (sidebarRoot_.empty()) return;
    const bool covered = symbolIndex_ && symbolIndex_->key == indexKey();
    if (!covered || SDL_GetTicks() - indexedAt_ > 15000) startIndexing();
    if (!covered) {
        const size_t total = indexJob_ ? indexJob_->total.load() : 0;
        goto_.items.push_back("Indexing");
        goto_.subtexts.push_back(total ? grouped(std::min<size_t>(indexJob_->done, total)) + " of " + counted(total, "file") : "listing files");
        goto_.data.push_back("");
        return;
    }
    const std::string needle = lowered(pattern);
    std::error_code ec;
    for (const auto& [path, file] : symbolIndex_->files) {
        std::string shown;
        for (const ProjectSymbol& symbol : file->symbols) {
            const std::string label = symbol.name + "  (" + symbol.kind + ")";
            if (!needle.empty() && lowered(label).find(needle) == std::string::npos) continue;
            if (shown.empty()) {
                shown = fs::relative(path, sidebarRoot_, ec).generic_string();
                if (ec || shown.rfind("..", 0) == 0) shown = path;
                ec.clear();
            }
            goto_.items.push_back(label);
            goto_.subtexts.push_back(shown + ":" + std::to_string(symbol.line));
            goto_.data.push_back(path + "|" + std::to_string(symbol.line));
            if (goto_.items.size() >= 200) return;
        }
    }
}

// Checks the files for changes first; the jump follows when that run ends, unless the caret has moved on by then.
void Application::gotoDefinition() {
    const std::string word = wordOrSelectionAtCursor();
    if (word.empty()) return;
    if (sidebarRoot_.empty()) { pluginStatusText_ = "Goto Definition needs an open folder"; pluginStatusUntil_ = SDL_GetTicks() + 3000; return; }
    definitionWord_ = word;
    definitionFrom_ = {activeTab_, selections_[0].cursor};
    startIndexing();
}

void Application::settleDefinition() {
    const std::string word = std::exchange(definitionWord_, std::string());
    if (word.empty() || !symbolIndex_ || selections_.empty() || definitionFrom_ != std::pair<size_t, size_t>{activeTab_, selections_[0].cursor}) return;
    std::vector<std::pair<std::string, size_t>> hits;
    for (const auto& [path, file] : symbolIndex_->files) for (const ProjectSymbol& symbol : file->symbols) if (symbol.name == word) hits.emplace_back(path, symbol.line);
    if (hits.size() == 1) openLocation(hits[0].first, hits[0].second);
    else if (hits.empty()) { pluginStatusText_ = "Definition of \"" + word + "\" not found"; pluginStatusUntil_ = SDL_GetTicks() + 3000; }
    else openGotoWithPrefix("@@" + word);
}
