#pragma once
// The symbols of the open folders, read on a background thread. Files that did not change since the last run are kept.
#include "Core/ExcludeRules.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

struct ProjectSymbol { std::string name, kind; size_t line = 0; };

struct IndexedFile {
    std::filesystem::file_time_type time{};
    std::uintmax_t size = 0;
    std::vector<ProjectSymbol> symbols;
};

struct SymbolIndex {
    struct Folder { std::string path; size_t files = 0, symbols = 0; };
    std::string key;                    // the folders it covers
    std::map<std::string, std::shared_ptr<const IndexedFile>> files;
    std::vector<Folder> folders;
    size_t symbolCount = 0, filesRead = 0;
    double seconds = 0.0;
    std::string finishedAt;             // time of day
    bool full = false;                  // stopped at the file limit
};

struct IndexJob {
    std::string key;
    std::atomic<size_t> done{0}, total{0};   // total stays 0 while the folders are being listed
    std::atomic<bool> cancel{false}, finished{false};
    std::chrono::steady_clock::time_point startedAt = std::chrono::steady_clock::now();
    std::shared_ptr<const SymbolIndex> result;   // set before finished
    std::thread worker;
    ~IndexJob() { cancel = true; if (worker.joinable()) worker.join(); }
};

std::shared_ptr<IndexJob> startIndexJob(const std::string& key, std::vector<std::pair<std::string, ExcludeRules>> folders, std::shared_ptr<const SymbolIndex> previous);
