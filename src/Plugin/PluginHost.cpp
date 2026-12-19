#include <mutex>
#include "Plugin/PluginHost.h"
#include "Plugin/ApiExtension.h"
#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <functional>
#include <regex>
#include <sstream>
#include <set>
#include <zlib.h>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

static uint16_t le16(const std::vector<unsigned char>& data, size_t off) {
    if (off + 2 > data.size()) return 0;
    return static_cast<uint16_t>(data[off] | (data[off + 1] << 8));
}

static uint32_t le32(const std::vector<unsigned char>& data, size_t off) {
    if (off + 4 > data.size()) return 0;
    return static_cast<uint32_t>(data[off] | (data[off + 1] << 8) | (data[off + 2] << 16) | (data[off + 3] << 24));
}

static bool isSafeZipPath(const std::string& name) {
    if (name.empty() || name[0] == '/' || name[0] == '\\') return false;
    fs::path p(name);
    for (const auto& part : p) {
        if (part == "..") return false;
    }
    return true;
}

static bool inflateRawDeflate(const unsigned char* src, size_t srcLen, std::vector<unsigned char>& out) {
    z_stream zs{};
    zs.next_in = const_cast<Bytef*>(reinterpret_cast<const Bytef*>(src));
    zs.avail_in = static_cast<uInt>(srcLen);
    zs.next_out = reinterpret_cast<Bytef*>(out.data());
    zs.avail_out = static_cast<uInt>(out.size());
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) return false;
    int rc = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    return rc == Z_STREAM_END;
}

static bool extractZipToDirectory(const fs::path& zipPath, const fs::path& outDir) {
    std::ifstream in(zipPath, std::ios::binary);
    if (!in) return false;
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < 22) return false;

    size_t eocd = std::string::npos;
    size_t minOff = data.size() > 0x10000 + 22 ? data.size() - (0x10000 + 22) : 0;
    for (size_t off = data.size() - 22; off + 4 <= data.size() && off >= minOff; --off) {
        if (le32(data, off) == 0x06054b50) { eocd = off; break; }
        if (off == 0) break;
    }
    if (eocd == std::string::npos) return false;

    uint32_t cdSize = le32(data, eocd + 12);
    uint32_t cdOff = le32(data, eocd + 16);
    if (cdOff > data.size() || cdOff + cdSize > data.size()) return false;

    fs::create_directories(outDir);
    size_t p = cdOff;
    while (p + 46 <= data.size() && p < cdOff + cdSize) {
        if (le32(data, p) != 0x02014b50) return false;
        uint16_t flags = le16(data, p + 8);
        uint16_t method = le16(data, p + 10);
        uint32_t compSize = le32(data, p + 20);
        uint32_t uncompSize = le32(data, p + 24);
        uint16_t nameLen = le16(data, p + 28);
        uint16_t extraLen = le16(data, p + 30);
        uint16_t commentLen = le16(data, p + 32);
        uint32_t localOff = le32(data, p + 42);
        if (p + 46 + nameLen + extraLen + commentLen > data.size()) return false;
        std::string name(reinterpret_cast<const char*>(&data[p + 46]), nameLen);
        p += 46 + nameLen + extraLen + commentLen;
        if (name.empty() || name.back() == '/' || name.back() == '\\') continue;
        if ((flags & 1) != 0 || !isSafeZipPath(name)) continue;
        if (localOff + 30 > data.size() || le32(data, localOff) != 0x04034b50) return false;
        uint16_t localNameLen = le16(data, localOff + 26);
        uint16_t localExtraLen = le16(data, localOff + 28);
        size_t dataOff = localOff + 30 + localNameLen + localExtraLen;
        if (dataOff > data.size() || dataOff + compSize > data.size()) return false;
        std::vector<unsigned char> out(uncompSize);
        if (method == 0) {
            if (compSize != uncompSize) return false;
            std::copy(data.begin() + dataOff, data.begin() + dataOff + compSize, out.begin());
        } else if (method == 8) {
            if (!inflateRawDeflate(data.data() + dataOff, compSize, out)) return false;
        } else {
            continue;
        }
        fs::path target = outDir / fs::path(name);
        fs::create_directories(target.parent_path());
        std::ofstream file(target, std::ios::binary | std::ios::trunc);
        if (!file) return false;
        file.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
    }
    return true;
}

static std::string packageNameFromSublimePackage(const fs::path& path) {
    std::string name = path.filename().string();
    const std::string suffix = ".sublime-package";
    if (name.size() > suffix.size() && name.substr(name.size() - suffix.size()) == suffix) {
        name.resize(name.size() - suffix.size());
    }
    return name;
}

static std::vector<fs::path> materializeInstalledPackages(const std::string& packagesDir) {
    std::vector<fs::path> dirs;
    try {
        fs::path dataDir = fs::path(packagesDir).parent_path();
        fs::path installedDir = dataDir / "Installed Packages";
        fs::path cacheRoot = dataDir / "Cache" / "Installed Packages";
        if (!fs::exists(installedDir)) return dirs;
        fs::create_directories(cacheRoot);
        for (auto& entry : fs::directory_iterator(installedDir)) {
            if (!entry.is_regular_file() || entry.path().extension() != ".sublime-package") continue;
            std::string package = packageNameFromSublimePackage(entry.path());
            if (package.empty()) continue;
            fs::path outDir = cacheRoot / package;
            fs::path stamp = outDir / ".moreno_zip_stamp";
            auto zipSize = static_cast<unsigned long long>(fs::file_size(entry.path()));
            auto zipTime = static_cast<long long>(fs::last_write_time(entry.path()).time_since_epoch().count());
            std::string expected = std::to_string(zipSize) + ":" + std::to_string(zipTime);
            bool fresh = false;
            if (fs::exists(stamp)) {
                std::ifstream sf(stamp, std::ios::binary);
                std::string got;
                std::getline(sf, got);
                fresh = got == expected;
            }
            if (!fresh) {
                fs::remove_all(outDir);
                if (!extractZipToDirectory(entry.path(), outDir)) continue;
                std::ofstream sf(stamp, std::ios::binary | std::ios::trunc);
                sf << expected;
            }
            if (fs::exists(outDir)) dirs.push_back(outDir);
        }
    } catch (...) {}
    return dirs;
}

static std::mutex& ignoredPackagesMutex() { static std::mutex m; return m; }
static std::set<std::string>& ignoredPackages() { static std::set<std::string> s; return s; }

void PluginHost::setIgnoredPackages(const std::vector<std::string>& names) {
    std::lock_guard<std::mutex> lock(ignoredPackagesMutex());
    ignoredPackages() = std::set<std::string>(names.begin(), names.end());
}

bool PluginHost::packageIgnored(const std::string& name) {
    std::lock_guard<std::mutex> lock(ignoredPackagesMutex());
    return ignoredPackages().count(name) != 0;
}

static void discoverScriptsInPackageDir(const fs::path& packageRoot, std::vector<PluginHost::Script>& scripts) {
    try {
        if (!fs::exists(packageRoot)) return;
        for (auto& packageEntry : fs::directory_iterator(packageRoot)) {
            if (!packageEntry.is_directory()) continue;
            std::string package = packageEntry.path().filename().string();
            if (package == "User" || package == "0_package_control_loader" || PluginHost::packageIgnored(package)) continue;
            for (auto& fileEntry : fs::directory_iterator(packageEntry.path())) {
                if (!fileEntry.is_regular_file() || fileEntry.path().extension() != ".py") continue;
                scripts.push_back({package, fileEntry.path().string()});
            }
        }
    } catch (...) {}
}

static std::string normalizeSublimeJson(const std::string& text) {
    std::string withoutComments;
    withoutComments.reserve(text.size());
    bool inString = false, escaped = false;
    for (size_t i = 0; i < text.size(); ++i) {
        char ch = text[i];
        if (inString) {
            withoutComments += ch;
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
            continue;
        }
        if (ch == '"') { inString = true; withoutComments += ch; continue; }
        if (ch == '/' && i + 1 < text.size() && text[i + 1] == '/') {
            i += 2;
            while (i < text.size() && text[i] != '\n') ++i;
            if (i < text.size()) withoutComments += '\n';
            continue;
        }
        if (ch == '/' && i + 1 < text.size() && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i;
            ++i;
            continue;
        }
        withoutComments += ch;
    }
    std::string normalized;
    normalized.reserve(withoutComments.size());
    inString = false; escaped = false;
    for (size_t i = 0; i < withoutComments.size(); ++i) {
        char ch = withoutComments[i];
        if (inString) {
            normalized += ch;
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
            continue;
        }
        if (ch == '"') { inString = true; normalized += ch; continue; }
        if (ch == ',') {
            size_t next = i + 1;
            while (next < withoutComments.size() && std::isspace(static_cast<unsigned char>(withoutComments[next]))) ++next;
            if (next < withoutComments.size() && (withoutComments[next] == '}' || withoutComments[next] == ']')) continue;
        }
        normalized += ch;
    }
    return normalized;
}

static void discoverCommandPaletteEntriesInPackageDir(const fs::path& packageRoot, std::vector<PluginHost::Command>& commands) {
    try {
        if (!fs::exists(packageRoot)) return;
        for (auto& packageEntry : fs::directory_iterator(packageRoot)) {
            if (!packageEntry.is_directory() || PluginHost::packageIgnored(packageEntry.path().filename().string())) continue;
            fs::path commandFile = packageEntry.path() / (std::string("Default.") + std::string("sub") + "lime-commands");
            if (!fs::exists(commandFile)) continue;
            std::ifstream f(commandFile, std::ios::binary);
            if (!f) continue;
            std::ostringstream raw; raw << f.rdbuf();
            nlohmann::json j;
            j = nlohmann::json::parse(normalizeSublimeJson(raw.str()), nullptr, false);
            if (j.is_discarded()) continue;
            if (!j.is_array()) continue;
            for (auto& entry : j) {
                if (!entry.is_object()) continue;
                std::string name = entry.value("command", "");
                std::string caption = entry.value("caption", "");
                if (name.empty()) continue;
                if (caption.empty()) caption = PluginHost::commandCaptionFromName(name);
                commands.push_back({caption, name, commandFile.string()});
            }
        }
    } catch (...) {}
}

std::string PluginHost::legacyApiName() { return std::string("sub") + "lime"; }

std::vector<PluginHost::Script> PluginHost::discoverScripts(const std::string& packagesDir) {
    std::vector<Script> scripts;
    discoverScriptsInPackageDir(packagesDir, scripts);
    materializeInstalledPackages(packagesDir);
    size_t packedStart = scripts.size();
    fs::path dataDir = fs::path(packagesDir).parent_path();
    fs::path cacheRoot = dataDir / "Cache" / "Installed Packages";
    fs::path installedDir = dataDir / "Installed Packages";
    discoverScriptsInPackageDir(cacheRoot, scripts);
    for (size_t i = packedStart; i < scripts.size(); ++i) {
        try {
            fs::path scriptPath = scripts[i].path;
            fs::path rel = fs::relative(scriptPath, cacheRoot);
            if (rel.empty()) continue;
            auto it = rel.begin();
            if (it == rel.end()) continue;
            fs::path package = *it++;
            fs::path inner;
            for (; it != rel.end(); ++it) inner /= *it;
            fs::path archive = installedDir / (package.string() + ".sublime-package");
            if (!inner.empty() && fs::exists(archive)) {
                scripts[i].archive = archive.string();
                scripts[i].relativePath = inner.generic_string();
            }
        } catch (...) {}
    }
    return scripts;
}

std::string PluginHost::commandNameFromClass(const std::string& className) {
    std::string base = className;
    const std::string suffix = "Command";
    if (base.size() > suffix.size() && base.substr(base.size() - suffix.size()) == suffix) base.resize(base.size() - suffix.size());
    std::string out;
    for (size_t i = 0; i < base.size(); ++i) {
        char c = base[i];
        if (i > 0 && std::isupper((unsigned char)c) && (std::islower((unsigned char)base[i - 1]) || (i + 1 < base.size() && std::islower((unsigned char)base[i + 1])))) out += '_';
        out += (char)std::tolower((unsigned char)c);
    }
    return out;
}

std::string PluginHost::commandCaptionFromName(const std::string& name) {
    std::string out = "Plugin: ";
    bool cap = true;
    for (char c : name) {
        if (c == '_') { out += ' '; cap = true; continue; }
        out += cap ? (char)std::toupper((unsigned char)c) : c;
        cap = false;
    }
    return out;
}

std::string PluginHost::hostExecutablePath(const PluginHostPaths& paths) {
    return (fs::path(paths.exeDir) / "moreno_plugin_host.exe").string();
}

#ifdef _WIN32
static HANDLE pluginHostJob = nullptr;

static fs::path pluginHostPidPath(const PluginHostPaths& paths) {
    return fs::path(paths.dataDir) / "Local" / "plugin_host.pid";
}

static std::string pluginHostJobName(const PluginHostPaths& paths) {
    std::string key = paths.exeDir + "\n" + paths.dataDir;
    std::uint64_t hash = 1469598103934665603ull;
    for (unsigned char c : key) {
        hash ^= static_cast<std::uint64_t>(std::tolower(c));
        hash *= 1099511628211ull;
    }
    std::ostringstream name;
    name << "Local\\MorenoTextPluginHost-" << std::hex << hash;
    return name.str();
}

static bool sameHostProcess(HANDLE process, const fs::path& hostPath) {
    std::vector<char> path(32768);
    DWORD pathLen = static_cast<DWORD>(path.size());
    if (!QueryFullProcessImageNameA(process, 0, path.data(), &pathLen)) return false;
    std::error_code error;
    return fs::equivalent(fs::path(std::string(path.data(), pathLen)), hostPath, error) && !error;
}

static HANDLE openPluginHostProcess(DWORD pid, const fs::path& hostPath) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_SET_QUOTA | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!process) return nullptr;
    DWORD exitCode = 0;
    if (!GetExitCodeProcess(process, &exitCode) || exitCode != STILL_ACTIVE || !sameHostProcess(process, hostPath)) {
        CloseHandle(process);
        return nullptr;
    }
    return process;
}

static HANDLE findPluginHostProcess(const PluginHostPaths& paths, const fs::path& hostPath, DWORD& pid) {
    try {
        std::ifstream f(pluginHostPidPath(paths), std::ios::binary);
        unsigned long savedPid = 0;
        if (f >> savedPid) {
            HANDLE process = openPluginHostProcess(static_cast<DWORD>(savedPid), hostPath);
            if (process) {
                pid = static_cast<DWORD>(savedPid);
                return process;
            }
        }
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return nullptr;
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, L"moreno_plugin_host.exe") == 0) {
                    HANDLE process = openPluginHostProcess(entry.th32ProcessID, hostPath);
                    if (process) {
                        pid = entry.th32ProcessID;
                        CloseHandle(snapshot);
                        return process;
                    }
                }
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    } catch (...) {
    }
    return nullptr;
}

static bool ensurePluginHostJob(const PluginHostPaths& paths, const std::function<void(const std::string&)>& appendLog) {
    if (pluginHostJob) return true;
    pluginHostJob = CreateJobObjectA(nullptr, pluginHostJobName(paths).c_str());
    if (!pluginHostJob) {
        appendLog("[plugin-host] failed to create lifetime job: " + std::to_string(GetLastError()));
        return false;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(pluginHostJob, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        appendLog("[plugin-host] failed to configure lifetime job: " + std::to_string(GetLastError()));
        CloseHandle(pluginHostJob);
        pluginHostJob = nullptr;
        return false;
    }
    return true;
}

static bool attachPluginHostToJob(HANDLE process) {
    BOOL inJob = FALSE;
    if (!IsProcessInJob(process, pluginHostJob, &inJob)) return false;
    return inJob || AssignProcessToJobObject(pluginHostJob, process) == TRUE;
}

static bool terminateProcessIfSameHost(DWORD pid, const fs::path& hostPath, const std::function<void(const std::string&)>& appendLog) {
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!process) return false;
    bool terminated = false;
    DWORD exitCode = 0;
    if (GetExitCodeProcess(process, &exitCode) && exitCode == STILL_ACTIVE) {
        char path[MAX_PATH] = {};
        DWORD pathLen = MAX_PATH;
        bool sameHost = QueryFullProcessImageNameA(process, 0, path, &pathLen) &&
            fs::equivalent(fs::path(path), hostPath);
        if (sameHost) {
            TerminateProcess(process, 0);
            WaitForSingleObject(process, 1500);
            appendLog("[plugin-host] stopped stale host pid " + std::to_string(pid));
            terminated = true;
        }
    }
    CloseHandle(process);
    return terminated;
}

[[maybe_unused]] static void stopPreviousPluginHost(const PluginHostPaths& paths, const fs::path& hostPath, const std::function<void(const std::string&)>& appendLog) {
    fs::path pidPath = pluginHostPidPath(paths);
        try {
        if (!fs::exists(hostPath)) return;
        if (fs::exists(pidPath)) {
            std::ifstream f(pidPath, std::ios::binary);
            std::string text;
            std::getline(f, text);
            if (!text.empty()) terminateProcessIfSameHost(static_cast<DWORD>(std::stoul(text)), hostPath, appendLog);
            fs::remove(pidPath);
        }

        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snapshot == INVALID_HANDLE_VALUE) return;
        PROCESSENTRY32W entry = {};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snapshot, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, L"moreno_plugin_host.exe") == 0) {
                    terminateProcessIfSameHost(entry.th32ProcessID, hostPath, appendLog);
                }
            } while (Process32NextW(snapshot, &entry));
        }
        CloseHandle(snapshot);
    } catch (...) {
    }
}

static void writePluginHostPid(const PluginHostPaths& paths, DWORD pid) {
    try {
        fs::path pidPath = pluginHostPidPath(paths);
        fs::create_directories(pidPath.parent_path());
        std::ofstream f(pidPath, std::ios::binary | std::ios::trunc);
        f << pid;
    } catch (...) {
    }
}
#else
// POSIX: the host is the system python3 running the generated bootstrap. Its pid is kept in Local/plugin_host.pid.
static fs::path pluginHostPidPath(const PluginHostPaths& paths) {
    return fs::path(paths.dataDir) / "Local" / "plugin_host.pid";
}

static pid_t readLivePluginHostPid(const PluginHostPaths& paths) {
    try {
        long pid = 0;
        { std::ifstream f(pluginHostPidPath(paths)); f >> pid; }
        if (pid <= 1) return 0;
        std::ifstream cmd("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
        std::string line((std::istreambuf_iterator<char>(cmd)), std::istreambuf_iterator<char>());
        if (line.find("moreno_plugin_bootstrap.py") == std::string::npos) return 0;
        return static_cast<pid_t>(pid);
    } catch (...) { return 0; }
}

static void killPluginHost(const PluginHostPaths& paths) {
    pid_t pid = readLivePluginHostPid(paths);
    if (pid > 0) {
        kill(pid, SIGTERM);
        for (int i = 0; i < 30 && kill(pid, 0) == 0; ++i) usleep(50000);
        if (kill(pid, 0) == 0) kill(pid, SIGKILL);
    }
    std::error_code ec;
    fs::remove(pluginHostPidPath(paths), ec);
}
#endif

std::vector<PluginHost::Command> PluginHost::discoverCommandPaletteEntries(const std::string& packagesDir) {
    std::vector<Command> commands;
    discoverCommandPaletteEntriesInPackageDir(packagesDir, commands);
    materializeInstalledPackages(packagesDir);
    discoverCommandPaletteEntriesInPackageDir(fs::path(packagesDir).parent_path() / "Cache" / "Installed Packages", commands);
    return commands;
}

std::vector<PluginHost::Command> PluginHost::discoverCommands(const std::vector<Script>& scripts, const std::string& packagesDir) {
    std::vector<Command> commands;
    std::set<std::string> seen;
    commands = discoverCommandPaletteEntries(packagesDir);
    for (auto& command : commands) seen.insert(command.name);
    std::regex re(R"(class\s+([A-Za-z_][A-Za-z0-9_]*Command)\s*\([^)]*(?:TextCommand|WindowCommand|ApplicationCommand))");
    for (auto& script : scripts) {
        std::ifstream f(script.path, std::ios::binary);
        if (!f) continue;
        std::ostringstream ss; ss << f.rdbuf();
        std::string text = ss.str();
        for (auto it = std::sregex_iterator(text.begin(), text.end(), re); it != std::sregex_iterator(); ++it) {
            std::string name = commandNameFromClass((*it)[1].str());
            if (seen.find(name) != seen.end()) continue;
            seen.insert(name);
            commands.push_back({commandCaptionFromName(name), name, script.path});
        }
    }
    return commands;
}

bool PluginHost::writeBootstrapFiles(const PluginHostPaths& paths) {
    try {
        fs::path lib = fs::path(paths.libDir) / "python38";
        fs::create_directories(lib);
        std::string api = legacyApiName();
        {
            std::ofstream f(lib / (api + ".py"), std::ios::binary);
            if (!f) return false;
            f << "import inspect, json, os, re, sys, threading, time, types, uuid\n"
              << "ENCODED_POSITION = 0\n"
              << "DRAW_NO_FILL = 1\n"
              << "DRAW_NO_OUTLINE = 2\n"
              << "DRAW_SOLID_UNDERLINE = 4\n"
              << "DRAW_STIPPLED_UNDERLINE = 8\n"
              << "DRAW_SQUIGGLY_UNDERLINE = 16\n"
              << "HIDE_ON_MOUSE_MOVE_AWAY = 32\n"
              << "COOPERATE_WITH_AUTO_COMPLETE = 64\n"
              << "HOVER_TEXT = 1\n"
              << "INHIBIT_WORD_COMPLETIONS = 1\n"
              << "INHIBIT_EXPLICIT_COMPLETIONS = 2\n"
              << "KIND_ID_NAMESPACE = 1\n"
              << "KIND_ID_TYPE = 2\n"
              << "KIND_ID_VARIABLE = 3\n"
              << "KIND_VARIABLE = (KIND_ID_VARIABLE, 'v', 'Variable')\n"
              << "KIND_FUNCTION = (4, 'f', 'Function')\n"
              << "HIDDEN = 0\n"
              << "TRANSIENT = 1\n"
              << "PERSISTENT = 2\n"
              << "_settings_cache = {}\n"
              << "_timers = []\n"
              << "_thread_init = threading.Thread.__init__\n"
              << "def _moreno_thread_init(self, *args, **kwargs):\n"
              << "    if kwargs.get('daemon') is True: kwargs['daemon'] = False\n"
              << "    _thread_init(self, *args, **kwargs)\n"
              << "threading.Thread.__init__ = _moreno_thread_init\n"
              << "def version(): return '4205'\n"
              << "def platform():\n"
              << "    return 'windows' if sys.platform.startswith('win') else ('osx' if sys.platform == 'darwin' else 'linux')\n"
              << "def arch(): return 'x64' if sys.maxsize > 2**32 else 'x32'\n"
              << "def executable_path(): return os.environ.get('MORENO_EXE_PATH', '')\n"
              << "def packages_path(): return os.environ.get('MORENO_PACKAGES_DIR', '')\n"
              << "def installed_packages_path(): return os.environ.get('MORENO_INSTALLED_PACKAGES_PATH', '')\n"
              << "def cache_path(): return os.environ.get('MORENO_CACHE_PATH', '')\n"
              << "def html_format_command(value): return str(value).replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')\n"
              << "KEEP_OPEN_ON_FOCUS_LOST=1\n"
              << "def _package_roots():\n"
              << "    roots=[]; pkgs=packages_path(); cache=cache_path()\n"
              << "    if pkgs: roots.append(pkgs)\n"
              << "    if cache: roots.append(os.path.join(cache, 'Installed Packages'))\n"
              << "    return roots\n"
              << "def _resource_path(name):\n"
              << "    if name.startswith('Packages/'):\n"
              << "        parts=name.split('/', 2)\n"
              << "        if len(parts) == 3:\n"
              << "            for root in _package_roots():\n"
              << "                p=os.path.join(root, parts[1], parts[2])\n"
              << "                if os.path.exists(p): return p\n"
              << "    return ''\n"
              << "def load_resource(name):\n"
              << "    p=_resource_path(name)\n"
              << "    if not p and name == 'Packages/Default/Preferences.sublime-settings': return '{}'\n"
              << "    if not p: raise FileNotFoundError(name)\n"
              << "    return open(p, 'r', encoding='utf-8').read()\n"
              << "def find_resources(pattern):\n"
              << "    import fnmatch\n"
              << "    found=[]\n"
              << "    for root in _package_roots():\n"
              << "        if not os.path.isdir(root): continue\n"
              << "        for pkg in os.listdir(root):\n"
              << "            pkg_dir=os.path.join(root, pkg)\n"
              << "            if not os.path.isdir(pkg_dir): continue\n"
              << "            for base, _, files in os.walk(pkg_dir):\n"
              << "                for file in files:\n"
              << "                    rel=os.path.relpath(os.path.join(base, file), pkg_dir).replace(os.sep, '/')\n"
              << "                    if fnmatch.fnmatch(file, pattern) or fnmatch.fnmatch(rel, pattern): found.append('Packages/' + pkg + '/' + rel)\n"
              << "    return found\n"
              << "def _strip_json_comments(text):\n"
              << "    out=[]; in_str=False; esc=False; i=0\n"
              << "    while i < len(text):\n"
              << "        ch=text[i]\n"
              << "        if in_str:\n"
              << "            out.append(ch)\n"
              << "            if esc: esc=False\n"
              << "            elif ch=='\\\\': esc=True\n"
              << "            elif ch=='\"': in_str=False\n"
              << "            i+=1; continue\n"
              << "        if ch=='\"': in_str=True; out.append(ch); i+=1; continue\n"
              << "        if ch=='/' and i+1 < len(text) and text[i+1]=='/':\n"
              << "            while i < len(text) and text[i] not in '\\r\\n': i+=1\n"
              << "            continue\n"
              << "        if ch=='/' and i+1 < len(text) and text[i+1]=='*':\n"
              << "            i+=2\n"
              << "            while i+1 < len(text) and not (text[i]=='*' and text[i+1]=='/'):\n"
              << "                i+=1\n"
              << "            i+=2; continue\n"
              << "        out.append(ch); i+=1\n"
              << "    import re\n"
              << "    return re.sub(r',\\s*([}\\]])', r'\\1', ''.join(out))\n"
              << "def decode_value(text): return json.loads(_strip_json_comments(text))\n"
              << "def _settings_candidates(name):\n"
              << "    pkgs=packages_path(); cache=cache_path(); out=[]\n"
              << "    if pkgs:\n"
              << "        out.append(os.path.join(pkgs, 'User', name))\n"
              << "        for pkg in os.listdir(pkgs) if os.path.isdir(pkgs) else []:\n"
              << "            out.append(os.path.join(pkgs, pkg, name))\n"
              << "    if cache:\n"
              << "        root=os.path.join(cache, 'Installed Packages')\n"
              << "        for pkg in os.listdir(root) if os.path.isdir(root) else []:\n"
              << "            out.append(os.path.join(root, pkg, name))\n"
              << "    return out\n"
              << "def _load_json_with_comments(path):\n"
              << "    return decode_value(open(path, 'r', encoding='utf-8').read())\n"
              << "class Settings:\n"
              << "    def __init__(self, name): self.name=name; self.data={}; self._load()\n"
              << "    def _load(self):\n"
              << "        for path in _settings_candidates(self.name):\n"
              << "            try:\n"
              << "                self.data.update(_load_json_with_comments(path))\n"
              << "            except Exception: pass\n"
              << "    _defaults={'binary_file_patterns':[], 'file_exclude_patterns':[], 'folder_exclude_patterns':[], 'index_exclude_patterns':[], 'tab_size':4, 'translate_tabs_to_spaces':True, 'auto_complete_triggers':[], 'auto_complete_selector':'', 'rulers':[], 'show_definitions':True, 'trim_trailing_white_space_on_save':'none', 'ensure_newline_at_eof_on_save':False, 'default_line_ending':'unix', 'font_size':10, 'word_wrap':False, 'wrap_width':0}\n"
              << "    def get(self, key, default=None):\n"
              << "        if key in self.data: return self.data[key]\n"
              << "        return self._defaults.get(key) if default is None else default\n"
              << "    def set(self, key, value): self.data[key]=value\n"
              << "    def erase(self, key): self.data.pop(key, None)\n"
              << "    def has(self, key): return key in self.data\n"
              << "    def to_dict(self): return dict(self.data)\n"
              << "def load_settings(name):\n"
              << "    if name not in _settings_cache: _settings_cache[name]=Settings(name)\n"
              << "    return _settings_cache[name]\n"
              << "def save_settings(name):\n"
              << "    settings=load_settings(name); pkgs=packages_path(); path=os.path.join(pkgs, 'User', name)\n"
              << "    os.makedirs(os.path.dirname(path), exist_ok=True)\n"
              << "    with open(path, 'w', encoding='utf-8') as fp: json.dump(settings.data, fp, indent=2)\n"
              << "def status_message(msg):\n"
              << "    print('[status]', msg)\n"
              << "    bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "    if not bridge: return\n"
              << "    os.makedirs(bridge, exist_ok=True)\n"
              << "    with open(os.path.join(bridge, str(uuid.uuid4()) + '.request.json'), 'w', encoding='utf-8') as fp: json.dump({'type':'status_message','text':str(msg)}, fp)\n"
              << "def error_message(msg): print('[error]', msg)\n"
              << "def message_dialog(msg): print('[message]', msg)\n"
              << "def ok_cancel_dialog(msg, ok_title='OK'): print('[ok-cancel]', msg); return False\n"
              << "def set_clipboard(text): print('[clipboard]', text)\n"
              << "def set_timeout(fn, delay=0):\n"
              << "    if delay <= 0: fn(); return None\n"
              << "    t=threading.Timer(delay/1000.0, fn); t.daemon=True; t.start(); _timers.append(t); return t\n"
              << "def set_timeout_async(fn, delay=0): return set_timeout(fn, delay)\n"
              << "def cancel_timeout(timer):\n"
              << "    try: timer.cancel()\n"
              << "    except Exception: pass\n"
              << "def select_folder_dialog(on_done, on_cancel=None, directory=''):\n"
              << "    if on_cancel: on_cancel()\n"
              << "    return None\n"
              << "_view_registry = {}\n"
              << "def _invalidate_view_id(view_id):\n"
              << "    view=_view_registry.pop(int(view_id), None)\n"
              << "    if not view: return False\n"
              << "    view._valid=False; view._watching=False\n"
              << "    if view.window_obj:\n"
              << "        view.window_obj._views=[v for v in view.window_obj._views if v is not view]\n"
              << "        if getattr(view.window_obj, '_active_view', None) is view: view.window_obj._active_view=None\n"
              << "    return True\n"
              << "def _handle_bridge_lifecycle_request(data):\n"
              << "    if (data or {}).get('type') == 'view_closed':\n"
              << "        return _invalidate_view_id(int((data or {}).get('id', -1)))\n"
              << "    return False\n"
              << "def _snake_from_class(name):\n"
              << "    raw=name[:-7] if name.endswith('Command') else name; snake=''\n"
              << "    for i,ch in enumerate(raw):\n"
              << "        if i and ch.isupper() and (raw[i-1].islower() or (i+1 < len(raw) and raw[i+1].islower())): snake += '_'\n"
              << "        snake += ch.lower()\n"
              << "    return snake\n"
              << "def _find_command_class(cmd):\n"
              << "    import inspect, sys\n"
              << "    for mod in list(sys.modules.values()):\n"
              << "        if not mod: continue\n"
              << "        for obj in vars(mod).values():\n"
              << "            if inspect.isclass(obj) and obj.__name__.endswith('Command') and _snake_from_class(obj.__name__) == cmd: return obj\n"
              << "    return None\n"
              << "def _ensure_view_api(view):\n"
              << "    if view is None: return view\n"
              << "    def _retarget(self, path):\n"
              << "        self.settings().set('file_name', str(path))\n"
              << "        emit=getattr(self, '_emit', None)\n"
              << "        if emit: emit(False)\n"
              << "    if not callable(getattr(view, 'retarget', None)):\n"
              << "        setattr(view, 'retarget', types.MethodType(_retarget, view))\n"
              << "    return view\n"
              << "class Selection:\n"
              << "    def __init__(self, view): self.view=view; self.regions=[]\n"
              << "    def clear(self): self.regions.clear()\n"
              << "    def add(self, region): self.regions.append(region)\n"
              << "    def __len__(self): return len(self.regions)\n"
              << "    def __getitem__(self, index): return self.regions[index]\n"
              << "class View:\n"
              << "    _next_id=1\n"
              << "    _mirror=False\n"
              << "    def __init__(self, window):\n"
              << "        self.window_obj=window; self.id=View._next_id; View._next_id+=1; _view_registry[self.id]=self; self.text=''; self.title='untitled'; self._settings=Settings('<view>'); self._sel=Selection(self); self._read_only=False; self._dirty=False; self._valid=True; self._statuses={}; self._seen_bridge=set(); self._watching=not self._mirror; _ensure_view_api(self)\n"
              << "        if self._watching: self._watch_thread=threading.Thread(target=self._watch_bridge, daemon=False); self._watch_thread.start()\n"
              << "    def is_valid(self): return self._valid\n"
              << "    def is_dirty(self): return self._dirty\n"
              << "    def settings(self): return self._settings\n"
              << "    def name(self): return self.title\n"
              << "    def set_name(self, name): self.title=str(name); self._emit(False)\n"
              << "    def file_name(self): return self._settings.get('file_name')\n"
              << "    def retarget(self, path): self._settings.set('file_name', str(path)); self._emit(False)\n"
              << "    def set_scratch(self, value): self._settings.set('scratch', bool(value))\n"
              << "    def assign_syntax(self, value): self._settings.set('syntax', value)\n"
              << "    def set_syntax_file(self, value): self.assign_syntax(value)\n"
              << "    def set_read_only(self, value): self._read_only=bool(value)\n"
              << "    def set_status(self, key, value): self._statuses[str(key)]=str(value); status_message(value)\n"
              << "    def erase_status(self, key): self._statuses.pop(str(key), None)\n"
              << "    def add_regions(self, key, regions, scope='', icon='', flags=0): self._settings.set('regions_'+str(key), [repr(r) for r in (regions or [])])\n"
              << "    def erase_regions(self, key): self._settings.erase('regions_'+str(key))\n"
              << "    def size(self): return len(self.text)\n"
              << "    def sel(self): return self._sel\n"
              << "    def insert(self, edit, point, characters): self.text=self.text[:point]+str(characters)+self.text[point:]; self._dirty=True; self._set_cursor(point+len(str(characters))); self._emit(False)\n"
              << "    def replace(self, edit, region, characters): self.text=self.text[:region.begin()]+str(characters)+self.text[region.end():]; self._dirty=True; self._set_cursor(region.begin()+len(str(characters))); self._emit(False)\n"
              << "    def substr(self, region): return self.text[region.begin():region.end()] if hasattr(region, 'begin') else self.text[int(region):int(region)+1]\n"
              << "    def line(self, point):\n"
              << "        point=max(0,min(int(point),len(self.text))); start=self.text.rfind('\\n',0,point)+1; end=self.text.find('\\n',point)\n"
              << "        if end < 0: end=len(self.text)\n"
              << "        return Region(start,end)\n"
              << "    def viewport_position(self): return (0, 0)\n"
              << "    def set_viewport_position(self, position, animate=False): return None\n"
              << "    def _set_cursor(self, point): self._sel.clear(); self._sel.add(Region(point, point))\n"
              << "    def run_command(self, name, args=None):\n"
              << "        args=args or {}\n"
              << "        if name == 'insert':\n"
              << "            region=self._sel[0] if len(self._sel) else Region(len(self.text), len(self.text)); self.replace(None, region, args.get('characters','')); return\n"
              << "        if name == 'mark_clean': self._dirty=False; self._emit(False); return\n"
              << "        if name == 'move_to': self._emit(False); return\n"
              << "        cls=_find_command_class(name)\n"
              << "        if not cls: print('[view-command]', name, args); return\n"
              << "        inst=cls(self)\n"
              << "        try: inst.run(None, **args)\n"
              << "        except TypeError: inst.run(None)\n"
              << "    def _dispatch_text_command(self, command, args):\n"
              << "        _ensure_view_api(self)\n"
              << "        plugin_mod=__import__('sub'+'lime_plugin')\n"
              << "        for mod in list(sys.modules.values()):\n"
              << "            if not mod: continue\n"
              << "            for obj in vars(mod).values():\n"
              << "                try: is_listener=inspect.isclass(obj) and issubclass(obj, plugin_mod.EventListener) and obj is not plugin_mod.EventListener\n"
              << "                except Exception: is_listener=False\n"
              << "                if not is_listener: continue\n"
              << "                cb=getattr(obj(), 'on_text_command', None)\n"
              << "                if not cb: continue\n"
              << "                result=cb(self, command, args)\n"
              << "                if result:\n"
              << "                    name, new_args=result\n"
              << "                    self.run_command(name, new_args or {})\n"
              << "                    return\n"
              << "        self.run_command(command, args or {})\n"
              << "    def _dispatch_post_save(self):\n"
              << "        _ensure_view_api(self)\n"
              << "        plugin_mod=__import__('sub'+'lime_plugin')\n"
              << "        for mod in list(sys.modules.values()):\n"
              << "            if not mod: continue\n"
              << "            for obj in vars(mod).values():\n"
              << "                try: is_listener=inspect.isclass(obj) and issubclass(obj, plugin_mod.EventListener) and obj is not plugin_mod.EventListener\n"
              << "                except Exception: is_listener=False\n"
              << "                if not is_listener: continue\n"
              << "                cb=getattr(obj(), 'on_post_save', None)\n"
              << "                if not cb: continue\n"
              << "                try: cb(self)\n"
              << "                except Exception as e: print('[post-save-error]', e)\n"
              << "    def _dispatch_window_command(self, command, args):\n"
              << "        _ensure_view_api(self)\n"
              << "        if self.window_obj: self.window_obj._active_view=self\n"
              << "        plugin_mod=__import__('sub'+'lime_plugin')\n"
              << "        for mod in list(sys.modules.values()):\n"
              << "            if not mod: continue\n"
              << "            for obj in vars(mod).values():\n"
              << "                try: is_listener=inspect.isclass(obj) and issubclass(obj, plugin_mod.EventListener) and obj is not plugin_mod.EventListener\n"
              << "                except Exception: is_listener=False\n"
              << "                if not is_listener: continue\n"
              << "                cb=getattr(obj(), 'on_window_command', None)\n"
              << "                if not cb: continue\n"
              << "                result=cb(self.window_obj, command, args or {})\n"
              << "                if result:\n"
              << "                    name, new_args=result\n"
              << "                    self.window_obj.run_command(name, new_args or {})\n"
              << "                    return\n"
              << "        if self.window_obj: self.window_obj.run_command(command, args or {})\n"
              << "    def _handle_bridge_request(self, path):\n"
              << "        try:\n"
              << "            with open(path, 'r', encoding='utf-8') as fp: data=json.load(fp)\n"
              << "            req_type=data.get('type')\n"
              << "            if int(data.get('id',-1))!=self.id: return\n"
              << "            if req_type == 'view_closed':\n"
              << "                _invalidate_view_id(self.id)\n"
              << "                return\n"
              << "            if req_type not in ('view_text_command','view_window_command') or not self._valid: return\n"
              << "            self.text=str(data.get('content',''))\n"
              << "            self._dirty=True\n"
              << "            self._set_cursor(int(data.get('cursor', len(self.text))))\n"
              << "            if req_type == 'view_text_command': self._dispatch_text_command(str(data.get('command','insert')), data.get('args') or {})\n"
              << "            else: self._dispatch_window_command(str(data.get('command','')), data.get('args') or {})\n"
              << "        except Exception as e: print('[bridge-view-command-error]', e)\n"
              << "    def _watch_bridge(self):\n"
              << "        bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "        while self._watching:\n"
              << "            try:\n"
              << "                if bridge and os.path.isdir(bridge):\n"
              << "                    for name in os.listdir(bridge):\n"
              << "                        if not name.endswith('.request.json'): continue\n"
              << "                        path=os.path.join(bridge,name)\n"
              << "                        if path in self._seen_bridge: continue\n"
              << "                        self._seen_bridge.add(path); self._handle_bridge_request(path)\n"
              << "            except Exception as e: print('[bridge-watch-error]', e)\n"
              << "            time.sleep(0.05)\n"
              << "    def _emit(self, focus=False):\n"
              << "        if self._settings.get('output_panel') and not self.__dict__.get('_panel_shown'): return\n"
              << "        bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "        if not bridge: return\n"
              << "        os.makedirs(bridge, exist_ok=True)\n"
              << "        rid=str(uuid.uuid4()); request=os.path.join(bridge, rid + '.request.json')\n"
              << "        with open(request, 'w', encoding='utf-8') as fp: json.dump({'type':'view_update','id':self.id,'name':self.title,'content':self.text,'focus':bool(focus),'settings':self._settings.to_dict()}, fp)\n"
              << "class Window:\n"
              << "    def show_quick_panel(self, items, on_done, *args, **kwargs):\n"
              << "        bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "        if not bridge:\n"
              << "            on_done(-1); return\n"
              << "        os.makedirs(bridge, exist_ok=True)\n"
              << "        rid=str(uuid.uuid4())\n"
              << "        response=os.path.join(bridge, rid + '.response.json')\n"
              << "        request=os.path.join(bridge, rid + '.request.json')\n"
              << "        labels=[]\n"
              << "        rich=False\n"
              << "        plain=lambda value: re.sub(r'<[^>]*>', '', str(value)).replace('&amp;', '&').replace('&lt;', '<').replace('&gt;', '>')\n"
              << "        package_dates={}\n"
              << "        try:\n"
              << "            from package_control.package_manager import PackageManager\n"
              << "            package_dates=PackageManager().list_available_packages()\n"
              << "        except Exception: pass\n"
              << "        for item in items:\n"
              << "            if isinstance(item, QuickPanelItem):\n"
              << "                rich=True\n"
              << "                details=item.details if isinstance(item.details, (list, tuple)) else [item.details]\n"
              << "                link_url=''; link_text=''; clean_details=[]\n"
              << "                for detail in details:\n"
              << "                    match=re.search(r'<a href=\\\"([^\\\"]+)\\\">([^<]+)</a>', str(detail))\n"
              << "                    if match: link_url=match.group(1); link_text=match.group(2); detail=str(detail)[:match.start()] + str(detail)[match.end():]\n"
              << "                    clean_details.append(plain(detail))\n"
              << "                annotation=plain(item.annotation or '')\n"
              << "                if not annotation:\n"
              << "                    release=(package_dates.get(str(item.trigger), {}).get('releases') or [{}])[0]\n"
              << "                    date=release.get('date', '')\n"
              << "                    if date:\n"
              << "                        try:\n"
              << "                            from datetime import datetime\n"
              << "                            annotation='Updated on ' + datetime.strptime(date[:19], '%Y-%m-%d %H:%M:%S').strftime('%a %b %d, %Y')\n"
              << "                        except Exception: annotation='Updated on ' + str(date)\n"
              << "                labels.append({'title':plain(item.trigger),'details':clean_details,'annotation':annotation,'link_text':plain(link_text),'link_url':link_url})\n"
              << "            elif isinstance(item, (list, tuple)):\n"
              << "                labels.append({'title':plain(item[0]) if item else '', 'details':[plain(x) for x in item[1:] if x is not None], 'annotation':'','link_text':'','link_url':''})\n"
              << "            else: labels.append({'title':plain(item),'details':[],'annotation':'','link_text':'','link_url':''})\n"
              << "        print('[quick-panel]', len(labels), 'items')\n"
              << "        with open(request, 'w', encoding='utf-8') as fp: json.dump({'type':'quick_panel','items':labels,'rich':rich,'response':response}, fp)\n"
              << "        deadline=time.time()+120\n"
              << "        while time.time() < deadline:\n"
              << "            if os.path.exists(response):\n"
              << "                try:\n"
              << "                    with open(response, 'r', encoding='utf-8') as fp: index=int(json.load(fp).get('index', -1))\n"
              << "                    try: os.remove(response)\n"
              << "                    except Exception: pass\n"
              << "                except Exception: index=-1\n"
              << "                on_done(index); return\n"
              << "            time.sleep(0.05)\n"
              << "        on_done(-1)\n"
              << "    def show_input_panel(self, caption, initial_text, on_done, on_change=None, on_cancel=None):\n"
              << "        bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "        if not bridge:\n"
              << "            if on_cancel: on_cancel()\n"
              << "            return None\n"
              << "        os.makedirs(bridge, exist_ok=True)\n"
              << "        rid=str(uuid.uuid4())\n"
              << "        response=os.path.join(bridge, rid + '.response.json')\n"
              << "        request=os.path.join(bridge, rid + '.request.json')\n"
              << "        with open(request, 'w', encoding='utf-8') as fp: json.dump({'type':'input_panel','caption':str(caption),'initial_text':str(initial_text or ''),'response':response}, fp)\n"
              << "        deadline=time.time()+120\n"
              << "        while time.time() < deadline:\n"
              << "            if os.path.exists(response):\n"
              << "                try:\n"
              << "                    with open(response, 'r', encoding='utf-8') as fp: data=json.load(fp)\n"
              << "                    try: os.remove(response)\n"
              << "                    except Exception: pass\n"
              << "                except Exception: data={'accepted':False,'text':''}\n"
              << "                if data.get('accepted'):\n"
              << "                    text=str(data.get('text',''))\n"
              << "                    if on_change: on_change(text)\n"
              << "                    on_done(text)\n"
              << "                elif on_cancel:\n"
              << "                    on_cancel()\n"
              << "                return None\n"
              << "            time.sleep(0.05)\n"
              << "        if on_cancel: on_cancel()\n"
              << "        return None\n"
              << "    def run_command(self, name, args=None):\n"
              << "        args=args or {}\n"
              << "        if name == 'show_panel': self.show_panel(args.get('panel', '')); return\n"
              << "        if name == 'hide_panel': return\n"
              << "        cls=_find_command_class(name)\n"
              << "        if not cls: print('[window-command]', name, args); return\n"
              << "        plugin_mod=__import__('sub'+'lime_plugin')\n"
              << "        base=getattr(plugin_mod, 'WindowCommand', None)\n"
              << "        inst=cls(self) if base and issubclass(cls, base) else cls(None)\n"
              << "        try: inst.run(**args)\n"
              << "        except TypeError: inst.run()\n"
              << "    def new_file(self, *args, **kwargs):\n"
              << "        v=_ensure_view_api(View(self)); self._views.append(v); self._active_view=v; return v\n"
              << "    def open_file(self, path, *args, **kwargs):\n"
              << "        v=_ensure_view_api(View(self)); self._views.append(v); self._active_view=v; v.title=os.path.basename(str(path)); v._settings.set('file_name', str(path)); v._emit(True); return v\n"
              << "    def create_output_panel(self, name, *args, **kwargs):\n"
              << "        key=str(name)\n"
              << "        panel=getattr(self, '_output_panels', {}).get(key)\n"
              << "        if panel and panel.is_valid(): return _ensure_view_api(panel)\n"
              << "        v=_ensure_view_api(View(self)); v.settings().set('output_panel', key); v.set_name(key); v.set_scratch(True); self._views.append(v); self._output_panels[key]=v; return v\n"
              << "    def find_output_panel(self, name):\n"
              << "        panel=getattr(self, '_output_panels', {}).get(str(name))\n"
              << "        return _ensure_view_api(panel) if panel and panel.is_valid() else None\n"
              << "    def destroy_output_panel(self, name):\n"
              << "        panel=getattr(self, '_output_panels', {}).pop(str(name), None)\n"
              << "        if panel: panel._valid=False; self._views=[v for v in self._views if v is not panel]\n"
              << "    def show_panel(self, panel='', toggle=False):\n"
              << "        name=str(panel).split('.', 1)[1] if str(panel).startswith('output.') else str(panel)\n"
              << "        view=self.find_output_panel(name)\n"
              << "        if view: view.__dict__['_panel_shown']=True; view._emit(True); self.focus_view(view)\n"
              << "    def views(self):\n"
              << "        self._views=[_ensure_view_api(v) for v in self._views if getattr(v, 'is_valid', lambda: True)()]\n"
              << "        return list(self._views)\n"
              << "    def active_view(self):\n"
              << "        self.views()\n"
              << "        if getattr(self, '_active_view', None) and self._active_view.is_valid(): return _ensure_view_api(self._active_view)\n"
              << "        if self._views: return _ensure_view_api(self._views[-1])\n"
              << "        self._active_view=_ensure_view_api(View(self)); self._views.append(self._active_view); return self._active_view\n"
              << "    def focus_view(self, view):\n"
              << "        view=_ensure_view_api(view)\n"
              << "        if not view or not view.is_valid(): return\n"
              << "        self._active_view=view; self._active_view._emit(True)\n"
              << "Window._views = []\n"
              << "Window._active_view = None\n"
              << "Window._output_panels = {}\n"
              << "_active_window = Window()\n"
              << "def active_window(): return _active_window\n"
              << "def windows(): return []\n"
              << "class QuickPanelItem:\n"
              << "    def __init__(self, trigger='', details='', annotation='', kind=None): self.trigger=str(trigger); self.details=details; self.annotation=str(annotation); self.kind=kind\n"
              << "    def __str__(self): return self.trigger\n"
              << "class CompletionItem:\n"
              << "    @staticmethod\n"
              << "    def snippet_completion(trigger, annotation='', completion='', completion_format=None, kind=None, details=''): return (trigger, completion)\n"
              << "class CompletionList:\n"
              << "    def __init__(self, completions=None, flags=0): self.completions=completions or []; self.flags=flags\n"
              << "class Region:\n"
              << "    def __init__(self, a=0, b=None): self.a=a; self.b=a if b is None else b\n"
              << "    def begin(self): return min(self.a,self.b)\n"
              << "    def end(self): return max(self.a,self.b)\n"
              << "    def size(self): return abs(self.b-self.a)\n"
              << "    def empty(self): return self.a==self.b\n"
              << "    def contains(self, point):\n"
              << "        if hasattr(point, 'begin'): return self.begin() <= point.begin() and point.end() <= self.end()\n"
              << "        return self.begin() <= int(point) <= self.end()\n"
              << "from moreno_api_ext import install as _moreno_install\n"
              << "_moreno_install(sys.modules[__name__])\n";
        }
        {
            std::ofstream f(lib / "moreno_api_ext.py", std::ios::binary);
            if (!f) return false;
            f.write(reinterpret_cast<const char*>(kApiExtensionSource), static_cast<std::streamsize>(sizeof(kApiExtensionSource) - 1));
        }
        {
            std::ofstream f(lib / (api + "_plugin.py"), std::ios::binary);
            if (!f) return false;
            f << "class ApplicationCommand: pass\n"
              << "class WindowCommand:\n"
              << "    def __init__(self, window=None): self.window=window\n"
              << "class TextCommand:\n"
              << "    def __init__(self, view=None): self.view=view\n"
              << "class EventListener: pass\n"
              << "class ViewEventListener:\n"
              << "    def __init__(self, view=None): self.view=view\n"
              << "from moreno_api_ext import install_plugin as _moreno_install_plugin\n"
              << "_moreno_install_plugin(__import__('sys').modules[__name__])\n";
        }
        {
            std::ofstream f(lib / "moreno_plugin_bootstrap.py", std::ios::binary);
            if (!f) return false;
            f << "import importlib.util, os, sys, traceback, types, zipimport\n"
              << "_log=os.environ.get('MORENO_CONSOLE_LOG','')\n"
              << "if _log:\n"
              << "    os.makedirs(os.path.dirname(_log), exist_ok=True)\n"
              << "    _fp=open(_log, 'a', encoding='utf-8', buffering=1)\n"
              << "    sys.stdout=_fp; sys.stderr=_fp\n"
              << "sys.path.insert(0, os.environ['MORENO_API_PATH'])\n"
              << "for p in os.environ.get('MORENO_PACKAGE_PATHS','').split(os.pathsep):\n"
              << "    if p and p not in sys.path: sys.path.insert(0,p)\n"
              << "for item in os.environ.get('MORENO_PLUGIN_SCRIPTS','').split(os.pathsep):\n"
              << "    if not item: continue\n"
              << "    archive=''; rel=''\n"
              << "    if '\\t' in item:\n"
              << "        parts=item.split('\\t')\n"
              << "        package=parts[0]; script=parts[1] if len(parts)>1 else ''\n"
              << "        archive=parts[2] if len(parts)>2 else ''\n"
              << "        rel=parts[3] if len(parts)>3 else ''\n"
              << "    else:\n"
              << "        script=item; package=os.path.basename(os.path.dirname(script))\n"
              << "    module_name=os.path.splitext(os.path.basename(rel or script))[0]\n"
              << "    name=package + '.' + module_name\n"
              << "    try:\n"
              << "        print('reloading plugin ' + package + '.' + module_name)\n"
              << "        if package and package not in sys.modules:\n"
              << "            pkg_mod=types.ModuleType(package)\n"
              << "            pkg_mod.__path__=[archive or os.path.dirname(script)]\n"
              << "            pkg_mod.__package__=package\n"
              << "            pkg_mod.__file__=archive or os.path.dirname(script)\n"
              << "            sys.modules[package]=pkg_mod\n"
              << "        if archive:\n"
              << "            zmod=os.path.splitext(rel.replace('\\\\','/'))[0].replace('/','.')\n"
              << "            loader=zipimport.zipimporter(archive)\n"
              << "            code=loader.get_code(zmod)\n"
              << "            mod=types.ModuleType(name)\n"
              << "            mod.__loader__=loader\n"
              << "            mod.__file__=loader.get_filename(zmod)\n"
              << "            mod.__spec__=importlib.util.spec_from_loader(name, loader, origin=mod.__file__)\n"
              << "            mod.__package__=package\n"
              << "            sys.modules[name]=mod\n"
              << "            exec(code, mod.__dict__)\n"
              << "        else:\n"
              << "            spec=importlib.util.spec_from_file_location(name, script)\n"
              << "            mod=importlib.util.module_from_spec(spec)\n"
              << "            mod.__package__=package\n"
              << "            sys.modules[name]=mod\n"
              << "            spec.loader.exec_module(mod)\n"
              << "        cb=getattr(mod,'plugin_loaded',None)\n"
              << "        if cb: cb()\n"
              << "        print('[plugin-loaded]', script)\n"
              << "    except Exception:\n"
              << "        traceback.print_exc()\n";
            f << "def _dispatch_window_command(cmd, args=None):\n"
              << "    import inspect\n"
              << "    args=args or {}\n"
              << "    for mod in list(sys.modules.values()):\n"
              << "        if not mod: continue\n"
              << "        for obj in vars(mod).values():\n"
              << "            if not inspect.isclass(obj): continue\n"
              << "            name=obj.__name__\n"
              << "            if name.endswith('Command'):\n"
              << "                raw=name[:-7]\n"
              << "                snake=''\n"
              << "                for i,ch in enumerate(raw):\n"
              << "                    if i and ch.isupper() and (raw[i-1].islower() or (i+1 < len(raw) and raw[i+1].islower())): snake += '_'\n"
              << "                    snake += ch.lower()\n"
              << "                if snake == cmd:\n"
              << "                    print('[plugin-command]', cmd)\n"
              << "                    api_mod=__import__('sub'+'lime')\n"
              << "                    plugin_mod=__import__('sub'+'lime_plugin')\n"
              << "                    window_base=getattr(plugin_mod, 'WindowCommand', None)\n"
              << "                    text_base=getattr(plugin_mod, 'TextCommand', None)\n"
              << "                    if window_base and issubclass(obj, window_base): inst=obj(api_mod.active_window())\n"
              << "                    elif text_base and issubclass(obj, text_base): inst=obj(api_mod.active_window().active_view())\n"
              << "                    else: inst=obj()\n"
              << "                    try: inst.run(**args)\n"
              << "                    except TypeError:\n"
              << "                        try: inst.run()\n"
              << "                        except TypeError: inst.run(None)\n"
              << "                    return True\n"
              << "    print('[plugin-command-missing]', cmd)\n"
              << "    return False\n"
              << "cmd=os.environ.get('MORENO_PLUGIN_COMMAND','')\n"
              << "if cmd:\n"
              << "    _dispatch_window_command(cmd)\n"
              << "    if os.environ.get('MORENO_PLUGIN_PERSISTENT','') != '1': raise SystemExit(0)\n"
              << "if os.environ.get('MORENO_PLUGIN_PERSISTENT','') == '1':\n"
              << "    import json, time\n"
              << "    bridge=os.environ.get('MORENO_BRIDGE_DIR','')\n"
              << "    seen=set()\n"
              << "    print('[plugin-host] persistent ready')\n"
              << "    while True:\n"
              << "        try:\n"
              << "            if bridge and os.path.isdir(bridge):\n"
              << "                for name in sorted(os.listdir(bridge)):\n"
              << "                    if not name.endswith('.request.json'): continue\n"
              << "                    path=os.path.join(bridge, name)\n"
              << "                    if path in seen: continue\n"
              << "                    seen.add(path)\n"
              << "                    try:\n"
              << "                        with open(path, 'r', encoding='utf-8') as fp: data=json.load(fp)\n"
              << "                    except FileNotFoundError:\n"
              << "                        continue\n"
              << "                    api_mod=__import__('sub'+'lime')\n"
              << "                    lifecycle=getattr(api_mod, '_handle_bridge_lifecycle_request', None)\n"
              << "                    if lifecycle and lifecycle(data): continue\n"
              << "                    if data.get('type') == 'view_event':\n"
              << "                        try: __import__('sub'+'lime_plugin').handle_view_event(data)\n"
              << "                        except Exception: traceback.print_exc()\n"
              << "                        try: os.remove(path)\n"
              << "                        except OSError: pass\n"
              << "                        continue\n"
              << "                    if data.get('type') == 'window_event':\n"
              << "                        try: __import__('sub'+'lime_plugin').handle_window_event(data)\n"
              << "                        except Exception: traceback.print_exc()\n"
              << "                        try: os.remove(path)\n"
              << "                        except OSError: pass\n"
              << "                        continue\n"
              << "                    if data.get('type') == 'query_context':\n"
              << "                        try: __import__('sub'+'lime_plugin').handle_query_context(data)\n"
              << "                        except Exception: traceback.print_exc()\n"
              << "                        try: os.remove(path)\n"
              << "                        except OSError: pass\n"
              << "                        continue\n"
              << "                    if data.get('type') == 'completion_query':\n"
              << "                        try: __import__('sub'+'lime_plugin').handle_completion_query(data)\n"
              << "                        except Exception: traceback.print_exc()\n"
              << "                        try: os.remove(path)\n"
              << "                        except OSError: pass\n"
              << "                        continue\n"
              << "                    if data.get('type') != 'plugin_command': continue\n"
              << "                    _dispatch_window_command(str(data.get('command','')), data.get('args') or {})\n"
              << "        except Exception:\n"
              << "            traceback.print_exc()\n"
              << "        time.sleep(0.05)\n";
        }
        return true;
    } catch (...) { return false; }
}

bool PluginHost::writeCommandRequest(const PluginHostPaths& paths, const std::string& commandName) {
    if (commandName.empty()) return false;
    try {
        fs::path bridge = fs::path(paths.dataDir) / "Local" / "PluginBridge";
        fs::create_directories(bridge);
        nlohmann::json j;
        j["type"] = "plugin_command";
        j["command"] = commandName;
        j["args"] = nlohmann::json::object();
        auto now = std::chrono::steady_clock::now().time_since_epoch();
        auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
        fs::path request = bridge / (std::to_string(stamp) + "-command.request.json");
        std::ofstream f(request, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump();
        return true;
    } catch (...) {
        return false;
    }
}

void PluginHost::launchHost(const PluginHostPaths& paths, const std::string& commandName, bool persistent) {
    auto scripts = discoverScripts(paths.packagesDir);
    if (scripts.empty() || !writeBootstrapFiles(paths)) return;
    std::string scriptList, packageList;
    for (auto& script : scripts) {
        if (!scriptList.empty()) scriptList += ';';
        scriptList += script.package + "\t" + script.path + "\t" + script.archive + "\t" + script.relativePath;
        fs::path packageDir = script.archive.empty() ? fs::path(script.path).parent_path() : fs::path(script.archive);
        std::string packagePath = packageDir.string();
        if (packageList.find(packagePath) == std::string::npos) {
            if (!packageList.empty()) packageList += ';';
            packageList += packagePath;
        }
    }
    fs::path boot = fs::path(paths.libDir) / "python38" / "moreno_plugin_bootstrap.py";
#ifdef _WIN32
    fs::path log = fs::path(paths.dataDir) / "Local" / "Console.log";
    fs::path bridge = fs::path(paths.dataDir) / "Local" / "PluginBridge";
    fs::path host = hostExecutablePath(paths);
    fs::create_directories(log.parent_path());
    fs::create_directories(bridge);
    auto appendLog = [&](const std::string& line) {
        try {
            std::ofstream out(log, std::ios::binary | std::ios::app);
            out << line << "\n";
        } catch (...) {}
    };
    if (!fs::exists(host)) {
        appendLog("[plugin-host] missing bundled host: " + host.string());
        return;
    }
    fs::create_directories(fs::path(paths.exeDir) / "Packages");
    appendLog("[plugin-host] loading " + std::to_string(scripts.size()) + " plugin scripts");
    for (const auto& script : scripts) {
        if (script.package == "Package Control") appendLog("[plugin-host] found Package Control: " + script.path);
    }
    if (persistent) {
        if (!ensurePluginHostJob(paths, appendLog)) return;
        DWORD existingPid = 0;
        HANDLE existingHost = findPluginHostProcess(paths, host, existingPid);
        if (existingHost) {
            if (attachPluginHostToJob(existingHost)) {
                writePluginHostPid(paths, existingPid);
                CloseHandle(existingHost);
                return;
            }
            TerminateProcess(existingHost, 0);
            WaitForSingleObject(existingHost, 1500);
            appendLog("[plugin-host] replaced host that was outside the lifetime job");
            CloseHandle(existingHost);
        }
    }
    SetEnvironmentVariableA("MORENO_EXE_PATH", (fs::path(paths.exeDir) / "moreno_text.exe").string().c_str());
    SetEnvironmentVariableA("MORENO_API_PATH", (fs::path(paths.libDir) / "python38").string().c_str());
    SetEnvironmentVariableA("MORENO_PACKAGES_DIR", paths.packagesDir.c_str());
    SetEnvironmentVariableA("MORENO_PACKAGES_PATH", paths.packagesDir.c_str());
    SetEnvironmentVariableA("MORENO_INSTALLED_PACKAGES_PATH", paths.installedPackagesDir.c_str());
    SetEnvironmentVariableA("MORENO_CACHE_PATH", paths.cacheDir.c_str());
    SetEnvironmentVariableA("MORENO_PACKAGE_PATHS", packageList.c_str());
    SetEnvironmentVariableA("MORENO_PLUGIN_SCRIPTS", scriptList.c_str());
    SetEnvironmentVariableA("MORENO_PLUGIN_COMMAND", commandName.empty() ? nullptr : commandName.c_str());
    SetEnvironmentVariableA("MORENO_PLUGIN_PERSISTENT", persistent ? "1" : nullptr);
    SetEnvironmentVariableA("MORENO_CONSOLE_LOG", log.string().c_str());
    SetEnvironmentVariableA("MORENO_BRIDGE_DIR", bridge.string().c_str());
    std::string command = "\"" + host.string() + "\" \"" + boot.string() + "\"";
    STARTUPINFOA si = {}; si.cb = sizeof(si); si.dwFlags = STARTF_USESHOWWINDOW; si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    DWORD creationFlags = CREATE_NO_WINDOW | (persistent ? CREATE_SUSPENDED : 0);
    if (CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE, creationFlags, nullptr, paths.dataDir.c_str(), &si, &pi)) {
        if (persistent && !attachPluginHostToJob(pi.hProcess)) {
            TerminateProcess(pi.hProcess, 0);
            WaitForSingleObject(pi.hProcess, 1500);
            appendLog("[plugin-host] failed to attach host to lifetime job");
            CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
            return;
        }
        if (persistent) {
            writePluginHostPid(paths, pi.dwProcessId);
            if (ResumeThread(pi.hThread) == static_cast<DWORD>(-1)) {
                TerminateProcess(pi.hProcess, 0);
                WaitForSingleObject(pi.hProcess, 1500);
                appendLog("[plugin-host] failed to resume host");
                CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
                return;
            }
        }
        CloseHandle(pi.hProcess); CloseHandle(pi.hThread);
        return;
    } else {
        appendLog("[plugin-host] failed to launch bundled host: " + std::to_string(GetLastError()));
    }
#else
    fs::path log = fs::path(paths.dataDir) / "Local" / "Console.log";
    fs::path bridge = fs::path(paths.dataDir) / "Local" / "PluginBridge";
    fs::create_directories(log.parent_path());
    fs::create_directories(bridge);
    auto appendLog = [&](const std::string& line) {
        try {
            std::ofstream out(log, std::ios::binary | std::ios::app);
            out << line << "\n";
        } catch (...) {}
    };
    appendLog("[plugin-host] loading " + std::to_string(scripts.size()) + " plugin scripts");
    if (persistent) killPluginHost(paths);
    const char* pythonEnv = std::getenv("MORENO_PYTHON");
    std::string python = (pythonEnv && *pythonEnv) ? pythonEnv : "python3";
    std::vector<std::pair<std::string, std::string>> env = {
        {"MORENO_EXE_PATH", (fs::path(paths.exeDir) / "moreno_text").string()},
        {"MORENO_API_PATH", (fs::path(paths.libDir) / "python38").string()},
        {"MORENO_PACKAGES_DIR", paths.packagesDir},
        {"MORENO_PACKAGES_PATH", paths.packagesDir},
        {"MORENO_INSTALLED_PACKAGES_PATH", paths.installedPackagesDir},
        {"MORENO_CACHE_PATH", paths.cacheDir},
        {"MORENO_PACKAGE_PATHS", packageList},
        {"MORENO_PLUGIN_SCRIPTS", scriptList},
        {"MORENO_CONSOLE_LOG", log.string()},
        {"MORENO_BRIDGE_DIR", bridge.string()},
        {"MORENO_PARENT_PID", std::to_string(getpid())},
        {"PYTHONDONTWRITEBYTECODE", "1"},
    };
    std::string bootPath = boot.string(), pidPath = pluginHostPidPath(paths).string(), cwd = paths.dataDir;
    // Double fork so the host is reparented to init and never lingers as a zombie of the editor.
    pid_t child = fork();
    if (child < 0) { appendLog("[plugin-host] fork failed"); return; }
    if (child == 0) {
        pid_t host = fork();
        if (host != 0) _exit(host < 0 ? 1 : 0);
        setsid();
        for (auto& kv : env) setenv(kv.first.c_str(), kv.second.c_str(), 1);
        if (commandName.empty()) unsetenv("MORENO_PLUGIN_COMMAND"); else setenv("MORENO_PLUGIN_COMMAND", commandName.c_str(), 1);
        if (persistent) setenv("MORENO_PLUGIN_PERSISTENT", "1", 1); else unsetenv("MORENO_PLUGIN_PERSISTENT");
        if (persistent) {
            int pf = open(pidPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (pf >= 0) { std::string text = std::to_string(getpid()); (void)!write(pf, text.data(), text.size()); close(pf); }
        }
        int devnull = open("/dev/null", O_RDWR);
        int out = open(log.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (devnull >= 0) dup2(devnull, 0);
        if (out >= 0) { dup2(out, 1); dup2(out, 2); }
        for (int fd = 3; fd < 1024; ++fd) close(fd);
        if (chdir(cwd.c_str()) != 0) {}
        execlp(python.c_str(), python.c_str(), "-u", bootPath.c_str(), static_cast<char*>(nullptr));
        _exit(127);
    }
    int status = 0;
    waitpid(child, &status, 0);
#endif
}

void PluginHost::start(const PluginHostPaths& paths) { launchHost(paths, "", true); }
void PluginHost::stop(const PluginHostPaths& paths) {
    (void)paths;
#ifdef _WIN32
    if (pluginHostJob) {
        CloseHandle(pluginHostJob);
        pluginHostJob = nullptr;
    }
#else
    killPluginHost(paths);
#endif
}
void PluginHost::runCommand(const PluginHostPaths& paths, const std::string& commandName) {
    if (!writeCommandRequest(paths, commandName)) launchHost(paths, commandName, false);
}
