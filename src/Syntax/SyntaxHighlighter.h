#pragma once
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include "../Theme/ThemeEngine.h"

struct SyntaxToken {
    size_t start;
    size_t length;
    int scope; // index into color table
    int detail = 0; // the full scope stack (ScopeTable id) a .sublime-syntax gave this text; 0 when there is none
};

// Full scope stacks ("source.go meta.function.go entity.name.function.go") as small ids, shared by every highlighter.
struct ScopeTable {
    static int intern(const std::string& scopeStack);
    static std::string name(int id);
};

struct SyntaxColor {
    float r, g, b;
};

class SyntaxHighlighter {
public:
    SyntaxHighlighter();
    ~SyntaxHighlighter();
    void setLanguage(const std::string& ext);
    void setLanguageByName(const std::string& name);
    void setPluginSyntax(const std::string& syntaxPath, const std::string& colorSchemePath = "");
    void parse(const std::string& text);
    const std::string& languageName() const { return langName_; }
    // Uses a real .sublime-syntax for highlighting; scopes are reduced to the editor's token classes.
    void setSublimeSyntax(std::shared_ptr<class SublimeSyntax> syntax);
    bool usesSublimeSyntax() const { return sublime_ != nullptr; }
    static int classifyScope(const std::string& scope);
    // The full scope name at a byte offset when a .sublime-syntax is active (empty otherwise).
    std::string scopeNameAt(size_t pos) const;
    std::vector<SyntaxToken> highlightLine(std::string_view line, size_t lineOffset) const;
    const SyntaxColor& scopeColor(int scope) const;
    int scopeStyle(int scope) const;  // 1 = bold, 2 = italic
    // Same, but a token that came from a .sublime-syntax is coloured by its full scope stack
    const SyntaxColor& scopeColor(const SyntaxToken& token) const;
    int scopeStyle(const SyntaxToken& token) const;
    SyntaxColor backgroundColor() const;
    SyntaxColor lineHighlightColor() const;
    SyntaxColor gutterColor() const;
    SyntaxColor minimapBackgroundColor() const;
    int spaceCount() const { return tabSize_; }
    void setTabSize(int sz) { tabSize_ = sz; }
    bool useTabs() const { return useTabs_; }
    void setUseTabs(bool t) { useTabs_ = t; }
    void notifyEdit(size_t startByte, size_t oldEndByte, size_t newEndByte, size_t startRow, size_t startCol, size_t oldEndRow, size_t oldEndCol, size_t newEndRow, size_t newEndCol);
private:
    std::string langName_ = "Plain Text";
    int tabSize_ = 2;
    bool useTabs_ = false;
    enum class PluginSyntaxMode { None, Terminal, Irc, Pm, List, GScript, GOption };
    PluginSyntaxMode pluginSyntaxMode_ = PluginSyntaxMode::None;
    bool useLocalColors_ = false;
    void* parser_ = nullptr;
    void* tree_ = nullptr;
    const void* language_ = nullptr;
    std::shared_ptr<const std::vector<SyntaxToken>> treeTokens_;
    std::shared_ptr<class SublimeSyntax> sublime_;
    std::shared_ptr<class SublimeSyntax> pendingSublime_;
    mutable std::mutex tokenMutex_;
    std::condition_variable tokensShown_;
    uint64_t shownGeneration_ = 0;
    std::thread parseWorker_;
    std::mutex parseMutex_;
    std::condition_variable parseCv_;
    std::string pendingText_;
    const void* pendingLanguage_ = nullptr;
    uint64_t pendingGeneration_ = 0;
    std::atomic<uint64_t> latestGeneration_{0};
    bool parseRequested_ = false;
    bool parseStop_ = false;
    void ensureParseWorker();
    void parseWorkerLoop();
    void clearTokens();
    bool showTokens(uint64_t generation, std::vector<SyntaxToken> tokens, size_t end);
    std::unordered_set<std::string> keywords_;
    std::unordered_set<std::string> builtins_;
    std::unordered_set<std::string> types_;
    // scope indices: 0=plain, 1=keyword, 2=string, 3=comment, 4=number, 5=type, 6=builtin, 7=operator, 8=punctuation
    // 9=markup.heading, 10=bold, 11=italic, 12=raw/code, 13=link destination, 14=markdown markers, 15=link text
    SyntaxColor colors_[16] = {
        {0.671f, 0.698f, 0.749f}, // plain #abb2bf
        {0.776f, 0.471f, 0.867f}, // keyword #c678dd
        {0.596f, 0.765f, 0.475f}, // string #98c379
        {0.361f, 0.388f, 0.439f}, // comment #5c6370
        {0.820f, 0.604f, 0.400f}, // number #d19a66
        {0.898f, 0.753f, 0.482f}, // type #e5c07b
        {0.380f, 0.686f, 0.937f}, // builtin/function #61afef
        {0.337f, 0.714f, 0.761f}, // operator #56b6c2
        {0.671f, 0.698f, 0.749f}, // punctuation
        {0.776f, 0.471f, 0.867f}, {0.898f, 0.753f, 0.482f}, {0.596f, 0.765f, 0.475f}, {0.820f, 0.604f, 0.400f},
        {0.337f, 0.714f, 0.761f}, {0.337f, 0.714f, 0.761f}, {0.380f, 0.686f, 0.937f},
    };
    SyntaxColor localBackground_ = {0.118f, 0.118f, 0.133f};
    SyntaxColor localLineHighlight_ = {0.165f, 0.165f, 0.188f};
    SyntaxColor localGutter_ = {0.102f, 0.102f, 0.118f};
    SyntaxColor localMinimapBackground_ = {0.082f, 0.082f, 0.094f};
    bool isKeyword(const std::string& w) const { return keywords_.count(w); }
    bool isBuiltin(const std::string& w) const { return builtins_.count(w); }
    bool isType(const std::string& w) const { return types_.count(w); }
    void setupJS();
    void setupPython();
    void setupCPP();
    void setupGenericCode(const std::string& name);
    void setupPlainText();
    void setTreeSitterLanguage(const std::string& name, const void* language);
    std::vector<SyntaxToken> highlightPluginLine(std::string_view line, size_t lineOffset) const;
};
