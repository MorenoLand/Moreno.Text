#include "Core/SymbolIndex.h"
#include <SDL2/SDL.h>
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <regex>

namespace fs = std::filesystem;

namespace {

constexpr size_t kMaxFiles = 20000;
constexpr std::uintmax_t kMaxFileSize = 2u * 1024u * 1024u;

struct FoundFile { std::string path, ext; size_t folder; fs::file_time_type time; std::uintmax_t size; };

std::string lowerExtension(const fs::path& path) {
    std::string ext = path.extension().string();
    for (auto& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return ext;
}

bool oneOf(const std::string& value, std::initializer_list<const char*> list) {
    return std::any_of(list.begin(), list.end(), [&](const char* item) { return value == item; });
}

void listFolder(const IndexJob& job, const std::string& root, size_t folder, const ExcludeRules& rules, std::vector<FoundFile>& found, bool& full) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; it != end && !job.cancel; it.increment(ec)) {
        if (ec) break;
        if (found.size() >= kMaxFiles) { full = true; return; }
        try {   // a name the system's code page can't hold throws
            const std::string name = it->path().filename().string(), generic = it->path().generic_string();
            if (it->is_directory(ec)) {
                if (rules.excludesFolder(name, generic) || oneOf(name, {".git", ".svn", ".hg", "node_modules", "build", ".vs", "vcpkg_installed", "dist", "out", "target", "bin", "obj"})) it.disable_recursion_pending();
                continue;
            }
            if (rules.excludesFile(name, generic)) continue;
            const std::string ext = lowerExtension(it->path());
            if (!oneOf(ext, {".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".cs", ".java", ".js", ".jsx", ".ts", ".tsx", ".py", ".rb", ".go", ".rs", ".php", ".lua", ".swift", ".kt", ".scala", ".gd", ".pas", ".sh"})) continue;
            const std::uintmax_t size = it->file_size(ec);
            if (!ec && size <= kMaxFileSize) found.push_back({it->path().string(), ext, folder, it->last_write_time(ec), size});
        } catch (const std::exception&) {}
        ec.clear();
    }
}

// What a line must have before the patterns, which are slow, are tried on it.
bool mayDeclare(const std::string& line) {
    const size_t from = line.find_first_not_of(" \t\r\f\v");
    if (from == std::string::npos) return false;
    size_t to = from;
    while (to < line.size() && (std::isalnum(static_cast<unsigned char>(line[to])) || line[to] == '_')) ++to;
    return oneOf(line.substr(from, to - from), {"export", "public", "private", "protected", "static", "async", "pub", "abstract", "final", "default", "function", "def", "class", "struct", "enum", "interface", "trait", "fn", "func", "impl", "type", "namespace", "module", "object", "record", "union", "macro_rules"});
}

bool mayOpenFunction(const std::string& line) {
    if (line.empty() || !(std::isalpha(static_cast<unsigned char>(line[0])) || line[0] == '_') || line.find('(') == std::string::npos) return false;
    const char last = line[line.find_last_not_of(" \t\r\f\v")];
    return last == ')' || last == '{' || last == 't';   // t: const, noexcept
}

std::vector<ProjectSymbol> readSymbols(const IndexJob& job, const FoundFile& file) {
    static const std::regex keywordDef(R"(^\s*(?:export\s+|public\s+|private\s+|protected\s+|static\s+|async\s+|pub\s+|abstract\s+|final\s+|default\s+)*(function|def|class|struct|enum|interface|trait|fn|func|impl|type|namespace|module|object|record|union|macro_rules!)\s+([A-Za-z_][\w$]*))");
    static const std::regex cFunction(R"(^[A-Za-z_][\w:<>\*&\s,]*?[\s\*&]([A-Za-z_~][\w:]*)\s*\([^;{}]*\)\s*(?:const\s*)?(?:noexcept\s*)?\{?\s*$)");
    const bool cLike = oneOf(file.ext, {".c", ".cc", ".cpp", ".cxx", ".h", ".hpp", ".hh", ".cs", ".java"});
    std::vector<ProjectSymbol> symbols;
    std::ifstream in(file.path, std::ios::binary);
    std::string line;
    for (size_t number = 1; !job.cancel && std::getline(in, line); ++number) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() > 400) continue;
        std::smatch m;
        if (mayDeclare(line) && std::regex_search(line, m, keywordDef)) symbols.push_back({m[2].str(), m[1].str(), number});
        else if (cLike && mayOpenFunction(line) && std::regex_match(line, m, cFunction) && !oneOf(m[1].str(), {"if", "for", "while", "switch", "return", "else"})) symbols.push_back({m[1].str(), "function", number});
    }
    return symbols;
}

void runJob(IndexJob& job, const std::vector<std::pair<std::string, ExcludeRules>>& folders, const std::shared_ptr<const SymbolIndex>& previous) {
    SDL_SetThreadPriority(SDL_THREAD_PRIORITY_LOW);
    auto index = std::make_shared<SymbolIndex>();
    index->key = job.key;
    std::vector<FoundFile> found;
    for (size_t i = 0; i < folders.size(); ++i) {
        index->folders.push_back({folders[i].first});
        listFolder(job, folders[i].first, i, folders[i].second, found, index->full);
    }
    job.total = found.size();
    for (const FoundFile& file : found) {
        if (job.cancel) return;
        std::shared_ptr<const IndexedFile> entry;
        if (previous) if (auto known = previous->files.find(file.path); known != previous->files.end() && known->second->time == file.time && known->second->size == file.size) entry = known->second;
        if (!entry) {
            try { entry = std::make_shared<const IndexedFile>(IndexedFile{file.time, file.size, readSymbols(job, file)}); }
            catch (const std::exception&) { entry = std::make_shared<const IndexedFile>(IndexedFile{file.time, file.size, {}}); }   // a line the patterns give up on
            ++index->filesRead;
        }
        if (index->files.emplace(file.path, entry).second) {
            ++index->folders[file.folder].files;
            index->folders[file.folder].symbols += entry->symbols.size();
            index->symbolCount += entry->symbols.size();
        }
        ++job.done;
    }
    if (job.cancel) return;
    index->seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - job.startedAt).count();
    const std::time_t now = std::time(nullptr);
    char clock[16] = {};
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(clock, sizeof(clock), "%H:%M:%S", &local);
    index->finishedAt = clock;
    job.result = std::move(index);
    job.finished = true;
}

}  // namespace

std::shared_ptr<IndexJob> startIndexJob(const std::string& key, std::vector<std::pair<std::string, ExcludeRules>> folders, std::shared_ptr<const SymbolIndex> previous) {
    auto job = std::make_shared<IndexJob>();
    job->key = key;
    job->worker = std::thread([raw = job.get(), folders = std::move(folders), previous = std::move(previous)] {
        try { runJob(*raw, folders, previous); }
        catch (const std::exception&) { auto empty = std::make_shared<SymbolIndex>(); empty->key = raw->key; raw->result = empty; raw->finished = true; }
    });
    return job;
}
