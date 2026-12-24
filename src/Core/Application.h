#pragma once
#include <functional>
#include "Core/SpellChecker.h"
#include <deque>
#include <future>
#include <map>
#include <nlohmann/json_fwd.hpp>
#include <SDL2/SDL.h>
#include <string>
#include <vector>
#include <chrono>
#include <filesystem>
#include <cstdint>
#include <atomic>
#include <mutex>
#include <set>
#include <memory>
#include <string_view>
#include <tuple>
#include "Plugin/PluginHost.h"
#include "Platform/FileAssociations.h"
#include "Core/ExcludeRules.h"
#include "Core/GitStatus.h"
#include "Terminal/TerminalPanel.h"
#include "UI/SidebarMenu.h"

class Titlebar;
class Gutter;
class Minimap;
class StatusBar;
class SyntaxHighlighter;
class FileBackedBuffer;
struct SymbolIndex;
struct IndexJob;

struct AppPaths {
    std::string exeDir, dataDir, packagesDir, installedPackagesDir;
    std::string cacheDir, localDir, libDir, backupDir;
    bool portable = false;
};

struct ThemeColor;

struct SelRange {
    size_t anchor = 0, cursor = 0;
    SelRange() = default;
    SelRange(size_t pos) : anchor(pos), cursor(pos) {}
    SelRange(size_t a, size_t c) : anchor(a), cursor(c) {}
    bool hasSelection() const { return anchor != cursor; }
    size_t min() const { return anchor < cursor ? anchor : cursor; }
    size_t max() const { return anchor < cursor ? cursor : anchor; }
};

struct UndoStep {
    std::shared_ptr<const std::string> text;
    size_t cursorPos;
    std::chrono::steady_clock::time_point time;
};

struct FindState {
    bool active = false;
    bool replaceActive = false;
    std::string query;
    std::string replace;
    size_t qCur = 0, qAnc = 0, rCur = 0, rAnc = 0;   // caret and selection anchor in the two fields
    bool regex = false;
    bool caseSensitive = false;
    bool wholeWord = false;
    bool preserveCase = false;
    bool inSelection = false;
    std::vector<std::pair<size_t, size_t>> scope;   // ranges searched while inSelection is on, valid for a text of scopeSize bytes
    size_t scopeSize = 0;
    std::vector<size_t> matches, lengths;
    size_t currentMatch = 0;
};

struct GotoState {
    bool active = false;
    std::string query;
    size_t cur = 0, anc = 0;
    std::vector<std::string> items;
    std::vector<std::string> subtexts;
    std::vector<float> scores;
    std::vector<std::string> data;
    int selected = 0;
};

struct CommandPaletteState {
    bool active = false;
    std::string query;
    size_t cursor = 0;
    size_t anchor = 0;
    std::vector<int> results;
    int selected = 0;
    int scroll = 0;
    int hover = -1;
    bool scrollbarDragging = false;
    float scrollbarDragOffset = 0.f;
};

class FontAtlas;
struct PluginPaletteCommand {
    std::string caption;
    std::string name;
};

struct PluginQuickPanelState {
    bool active = false;
    bool submitted = false;
    bool rich = false;
    std::string requestPath;
    std::string responsePath;
    std::vector<std::string> items;
    std::vector<std::vector<std::string>> details;
    std::vector<std::string> annotations;
    std::vector<std::string> linkTexts;
    std::vector<std::string> linkUrls;
    std::vector<int> results;
    std::string query;
    size_t cur = 0, anc = 0;
    int selected = 0;
    int scroll = 0;
    bool scrollbarDragging = false;
    float scrollbarDragOffset = 0.f;
};

struct PluginInputPanelState {
    bool active = false;
    bool submitted = false;
    std::string requestPath;
    std::string responsePath;
    std::string caption;
    std::string text;
    size_t cur = 0, anc = 0;
};

struct DiffHunk {
    size_t newStart, newEnd, oldStart, oldEnd;
};

struct SnippetDef {
    std::string content, trigger, description, scope;
};

struct EditorGroup {
    size_t tab = 0;
};

struct TabBuffer {
    std::string text;
    std::string filePath;
    std::string fileName = "untitled";
    std::vector<SelRange> selections;
    float scrollY = 0.f;
    std::vector<UndoStep> undoStack, redoStack;
    size_t savedHash = 0;
    std::set<std::pair<int,int>> foldedRegions;
    std::set<int> bookmarks;
    std::set<size_t> inlineDiffOpen;
    bool dirty = false;
    bool binaryView = false;
    uintmax_t binaryFileSize = 0;
    uintmax_t binaryLoadedBytes = 0;
    bool preview = false;
    bool largeFileGuarded = false;
    uintmax_t largeFileSize = 0;
    size_t largeFileTotalLines = 0;
    size_t largeFileWindowFirstLine = 0;
    std::vector<uintmax_t> largeFileLineOffsets;
    uint64_t largeFileWindowStartByte = 0;
    uint64_t largeFileWindowEndByte = 0;
    std::shared_ptr<FileBackedBuffer> largeFileBuffer;
    float desiredCursorX = -1.f;
    std::string pluginSyntax;
    std::string pluginColorScheme;
    std::string manualSyntaxName;
    bool pluginOwned = false;
    uint64_t lastUsed = 0;   // larger means visited more recently
};

enum class StatusPopup { None, Indent, Syntax };

struct SidebarNode {
    std::string name, path, extension;
    bool folder = false;
    bool expanded = false;
    int depth = 0;
    std::vector<SidebarNode> children;
};

class Application {
public:
    static Application& instance();
    int run(int argc, char** argv);
    int runSelfTest(const std::string& resultPath);
    int runSnapshots(const std::string& folder);
    bool snapshotMode() const { return snapshotMode_; }
    bool isBorderlessMaximized() const { return borderlessMaximized_; }
    const AppPaths& paths() const { return paths_; }
    void quit();
    SyntaxHighlighter& syntax() { return *syntax_; }
    void newBuffer();
    void saveFile();
    void saveFileAs();
    void openFile(const std::string& path, bool preview = false);
    void openRecentFile(size_t index);
    const std::vector<std::string>& recentFiles() const { return recentFiles_; }
    void switchToTab(size_t index);
    void closeTab(size_t index);
    void closeTabs(std::vector<size_t> indexes);
    void closeCurrentTab() { closeTab(activeTab_); }
    void reopenClosedTab();
    // Tab selection: several tabs selected at once (Shift+click selects a range)
    std::set<size_t> selectedTabs_;
    void selectTabRange(size_t from, size_t to);
    void tabSelectionAction(int action, int arg = 0);  // 0 unselect others, 1 unselect to left, 2 right, 3 unselect current, 4 select to left, 5 right, 6 focus left, 7 right, 8 focus nth
    bool tabIsSelected(size_t index) const { return selectedTabs_.count(index) > 0; }
    void clearRecentFiles();
    void removeDeletedRecentFiles();
    void cancelFindInFiles();
    bool detachTabToNewWindow(size_t index);
    void openFileDialog();
    void openFolderDialog();
    void addFolderDialog();
    void toggleSidebar() { sidebarVisible_ = !sidebarVisible_; }
    void saveAll();
    void revertFile();
    void commandUndo() { doUndo(); }
    void commandRedo() { doRedo(); }
    void commandCut() { cutSelectionOrLine(); }
    void commandCopy() { copySelectionOrLine(); }
    void commandPaste() { pasteClipboard(false); }
    void commandPasteAndIndent() { pasteClipboard(true); }
    void commandSelectAll() { if (!selections_.empty()) { selections_[0].anchor = 0; selections_[0].cursor = textBuffer.size(); } }
    void commandFind() { findEditorFocus_ = false; findPanelIsInFiles_ = false; find_.active = true; find_.replaceActive = false; prefillFindQuery(); }
    void commandReplace() { findEditorFocus_ = false; findPanelIsInFiles_ = false; find_.active = true; find_.replaceActive = true; prefillFindQuery(); }
    void prefillFindQuery();
    void commandGotoAnything() { promptActive_ = false; goto_.active = true; goto_.query.clear(); goto_.selected = 0; goto_.items.clear(); }
    void commandPalette() { commandPalette_.active = true; commandPalette_.query.clear(); commandPalette_.cursor = commandPalette_.anchor = 0; commandPalette_.selected = 0; commandPalette_.scroll = 0; commandPalette_.hover = -1; updateCommandPalette(); }
    void toggleConsole();
    void toggleFullscreen();
    void toggleMinimap() { minimapVisible_ = !minimapVisible_; }
    void toggleWordWrap() { wordWrap_ = !wordWrap_; scrollX_ = 0.f; }
    void toggleMaximize();
    void toggleBoldText();
    void openSettingsFile();
    void openSettingsSplit();
    void openKeyBindingsFile();
    void importVimSettings(bool neovim);
    void swapLineUp();
    void swapLineDown();
    void duplicateLine();
    void deleteLine();
    void joinLines();
    void toggleLineComment();
    void toggleBlockComment();
    void convertCaseUpper();
    void convertCaseLower();
    void convertCaseTitle();
    void convertCaseSwap();
    void toggleBookmark();
    void nextBookmark();
    void selectAllBookmarks();
    void prevBookmark();
    void clearBookmarks();
    void indentSelection();
    void unindentSelection();
    void findNext();
    void findPrevious();
    void findAllSelect();
    void commandFindInFiles();
    void invertSelection();
    void expandSelectionToTag();
    void expandSelectionToLine();
    void expandSelectionToWord();
    void expandSelectionToParagraph();
    void expandSelectionToPreviousLine();
    void expandSelectionToBrackets();
    void expandSelectionToIndentation();
    void expandSelectionToBlock();
    void expandSelectionToScope();
    void splitSelectionIntoLines();
    void singleSelection();
    void toggleTabs();
    void toggleStatusBar();
    void toggleDistractionFree();
    void commandGotoSymbol() { openGotoWithPrefix("@"); }
    void commandGotoLine() { openGotoWithPrefix(":"); }
    void commandGotoWord() { openGotoWithPrefix("#"); }
    void jumpBack();
    void jumpForward();
    void openSyntaxPicker();
    static std::vector<std::string> syntaxLanguageNames();
    void setSyntaxByName(const std::string& name);
    void setTabWidth(int width);
    void setIndentUsingSpaces(bool spaces);
    void detectIndentation();
    void convertIndentationMenu(bool toSpaces);
    void openIndentationPicker();
    void insertLineBefore();
    void insertLineAfter();
    void deleteWordBackward();
    void deleteWordForward();
    void deleteToLineEnd();
    void deleteToLineStart();
    void transposeCharacters();
    void sortLines(bool caseSensitive);
    void reverseLines();
    void uniqueLines();
    void addPreviousLine();
    void addNextLine();
    void changeFontSize(int delta);
    FontAtlas& boldFontAtlas();
    const std::string& editorFontPath();
    bool loadEditorFont(int size);
    float backingScale() const;
    void openFontPicker();
    void updateFontResults(const std::string& pattern);
    void setFontFace(const std::string& name);
    std::string editorFontFace_, editorFontPath_;   // the setting last resolved and the file it led to
    std::vector<std::string> fontNames_;
    int boldAtlasSize_ = 0;
    float boldAtlasScale_ = 0.f;
    void resetFontSize();
    void newWindow();
    void closeAllFiles();
    void closeFolder();
    void refreshFolder();
    void openDocumentation();
    void reportBug();
    void showAbout();
    void foldCurrent();
    void unfoldCurrent();
    void commandFoldAll() { foldByLevel(1); }
    void commandUnfoldAll() { unfoldAll(); }
    void convertLineEndings(bool crlf);
    void useMacLineEndings();
    std::set<std::string> macLineEndingFiles_;  // files saved with CR line endings
    void nextTab();
    void previousTab();
    void selectTabByIndex(size_t index);
    void selectLastTab();
    void closeWindow() { quit(); }
    void findUnder(bool forward);
    void findAllUnder();
    void quickSkipNext();
    void useSelectionForFind();
    void useSelectionForReplace();
    void replaceNext();
    void setMark();
    void clearMark() { markPos_ = std::string::npos; }
    void stepTabStack(int direction);
    void endTabStack();
    void toggleSaveAllOnBuild();
    void showBuildResults();
    bool menuChecked(const std::string& label) const;
    void selectToMark();
    void deleteToMark();
    void swapWithMark();
    void yank();
    void showAtCenter();
    void wrapParagraph(size_t width);
    void jumpToMatchingBracket();
    void foldByLevel(int level);
    void showCompletions();
    void toggleMacroRecording();
    void playMacro();
    void saveMacro();
    bool macroRecording() const { return macroRecording_; }
    void saveMacroAs();
    void runMacroFile(const std::string& file);
    void runQueuedMacroCommand();
    void nextResult();
    void insertNewline();
    void loadKeymaps();
    std::string scopeAt(size_t pos) const;
    void showScopeName();
    static bool scopeSelectorMatches(const std::string& selector, const std::string& scope);
    bool evaluateKeyContext(const std::string& key, const std::string& op, const nlohmann::json& operand, bool matchAll);
    void registerCommandHandlers();
    void applyLiveSettings();
    std::string syntaxSettingsPath() const;
    void openSyntaxSettings();
    void applySyntaxSettings();
    bool syntaxSettingsActive_ = false;
    bool matchBracketsEnabled() const { return matchBrackets_; }
    void applySaveTransforms();
    void noteFileTime(const std::string& path);
    void pollExternalChanges();
    void pressTab(bool shift);
    void switchHeaderImplementation();
    void cloneTab(size_t index);
    void diffWithTab(size_t otherIndex);
    void splitView() { cloneTab(activeTab_); }
    void sidebarContextAction(int action, const SidebarNode& node);
    void openPrompt(const std::string& caption, const std::string& initial, std::function<void(const std::string&)> callback);
    bool createPath(const std::string& dir, const std::string& name, bool folder, std::string& created);
    bool renamePath(const std::string& oldPath, const std::string& newName);
    bool deletePath(const std::string& path);
    void refreshSidebarTree();
    bool sidebarHolds(const std::string& path);
    void revealInSidebar();
    void toggleSpellCheck();
    void nextMisspelling();
    void previousMisspelling();
    void addWordToDictionary();
    void openSpellSuggestions();
    void openDictionaryPicker();
    void chooseDictionary(const std::string& path);
    void newPlugin();
    void newSnippet();
    void newSyntax();
    void newBuildSystem();
    void openMouseBindings();
    void showFileAssociations();   // choose which file extensions Moreno Text opens (Windows)
    bool handleDialogEvent(const SDL_Event& e);   // About and File Associations: true when the event was theirs
    struct OpenPopup;
    bool describeOpenPopup(OpenPopup& popup, float caretX, float caretY);
    float statusPopupWidth();
    std::string caretSummary(size_t line, size_t column) const;
    float acListWidth();
    static constexpr float kFindRowH = 32.f;
    float findBarHeight() const { return find_.active ? (find_.replaceActive ? kFindRowH * 2.f : kFindRowH) : 0.f; }
    struct FindBarLayout;
    FindBarLayout findBarLayout(float windowW, float windowH) const;
    float gotoPanelWidth(float windowW) const { return std::max(260.f, std::min(600.f, windowW - 48.f)); }
    void drawDialogs(float windowW, float windowH);
    bool aboutOpen_ = false;
    bool assocOpen_ = false;
    std::vector<FileAssociations::Entry> assocEntries_;
    int assocScroll_ = 0, assocHoverRow_ = -1, assocHoverButton_ = -1;
    std::string assocAdd_, assocStatus_;
    size_t assocAddCur_ = 0, assocAddAnc_ = 0;
    void browsePackages();
    void openPackageFilePicker();
    void copyAsHtml();
    void printDocument();
    std::string exportToHtml(bool wholeDocument);
    void nextModification();
    void previousModification();
    void revertHunk();
    void revertAllModifications();
    void toggleInlineDiff(bool preferHide = false);
    void diffWithSaved();
    void showDiff(const std::string& oldName, const std::string& oldText, const std::string& newName, const std::string& newText);
    void replaceRanges(const std::vector<std::pair<SelRange, std::string>>& changes);
    void replaceSelections(const std::function<std::string(const std::string&)>& change);
    void rot13Selection();
    void encodeHtmlSelection();
    void evaluateSelection();
    void trimTrailingWhitespace();
    std::string linkAt(size_t pos) const;
    void openLinkAtCursor();
    void openTerminalIn(const std::string& dir);
    void openTerminalHere();
    void newTerminal();
    void showTerminal(bool on);
    void toggleTerminal();
    bool terminalShown() const { return terminal_.visible(); }
    std::string terminalDir() const;
    void layoutTerminal(int windowW, int windowH);
    void drawTerminal(float windowH);
    bool handleTerminalKey(const SDL_Event& e);
    bool handleTerminalMouse(const SDL_Event& e);
    float bottomInset() const;   // height of the status bar and the terminal below the text
    void setStatus(const std::string& text);
    TerminalPanel terminal_;
    SDL_Cursor* panelResizeCursor_ = nullptr;
    void openInBrowser();
    void openContainingFolder();
    void renameCurrentFile();
    struct ImageView { unsigned int texture = 0; int width = 0, height = 0; float zoom = 0.f, panX = 0.f, panY = 0.f; bool loaded = false; std::filesystem::file_time_type stamp{}; };
    static bool isImagePath(const std::string& path);
    ImageView* imageFor(const std::string& path, bool binary);
    static float imageZoom(const ImageView& image, float width, float height);
    void drawImage(ImageView& image, float left, float top, float right, float bottom, float windowH);
    std::string imageSummary(const ImageView& image, float width, float height) const;
    bool handleImageEvent(const SDL_Event& e, float left, float top, float right, float bottom);
    void toggleHexView();
    std::map<std::string, ImageView> images_;
    std::set<std::string> hexPaths_;   // files shown as bytes on request
    bool imageDragging_ = false;
    struct SidebarRow { int tab = -1; SidebarNode* node = nullptr; SidebarNode* parent = nullptr; float y = 0.f; };
    std::vector<SidebarRow> sidebarRows();
    float sidebarFilesH() const;
    void focusSidebar();
    void toggleOpenFiles();
    bool handleSidebarKey(const SDL_Event& e);
    bool clickOpenFile(const SDL_Event& e, float top);
    void drawOpenFiles(class FontAtlas& font, std::vector<float>& v, const std::function<void(const std::string&, float, float, float, const ThemeColor&)>& text, float top, float bottom, float scale);
    bool openFilesShown_ = false, sidebarFocus_ = false;
    size_t sidebarCursor_ = 0;
    bool applySession(const nlohmann::json& data);
    void openWorkspace(const std::string& path);
    void saveWorkspaceTo(const std::string& path);
    void closeWorkspace();
    void workspaceDialog(bool save);
    std::string workspaceFile_;
    void toggleMenuBar();
    enum class ViMode { Normal, Insert, Visual, VisualLine };
    struct ViMotion { size_t from = 0, to = 0; bool lines = false, inclusive = false, object = false, jump = false, keepX = false; };
    void loadViSetting();
    void toggleViMode();
    bool handleViEvent(const SDL_Event& e);
    bool viCommanding() const;
    const char* viModeName() const;
    void viRun();
    int viReadMotion(const std::string& keys, size_t& i, int count, bool forOperator, size_t pos, ViMotion& m);
    void viOperate(const std::string& op, char reg, size_t a, size_t b, bool lines);
    void viPaste(char reg, bool afterCaret, int count);
    void viPlace(size_t pos);
    void viEnterInsert(size_t pos);
    void viLeave();
    void viStore(char reg, const std::string& text, bool lines);
    void viColon(const std::string& command);
    bool viOn_ = false, viRepeating_ = false;
    ViMode viMode_ = ViMode::Normal;
    std::string viKeys_, viChange_, viInserted_;
    char viFind_ = '\0', viFindChar_ = '\0';
    size_t viAnchor_ = 0, viCursor_ = 0, viInsertAt_ = 0;
    std::map<char, std::pair<std::string, bool>> viRegisters_;
    std::map<std::pair<size_t, char>, size_t> viMarks_;
    void openProject();
    void openProjectFile(const std::string& path);
    void saveProjectAs();
    void editProject();
    void closeProject();
    void openRecentProjectPicker();
    void openReopenEncodingPicker();
    void openSaveEncodingPicker();
    static std::vector<std::string> encodingNames();
    void reopenWithEncoding(const std::string& name);
    void saveWithEncoding(const std::string& name);
    void applyEncodingChoice(const std::string& data);
    void setRuler(int column);
    void setWrapColumn(int column);
    void softUndo();
    void softRedo();
    void openPasteHistory();
    void convertIdentifierCase(int style);
    void closeTag();
    void foldTagAttributes();
    void reindent();
    void shuffleLines();
    void permuteSelections(int mode);
    void trackSelectionHistory();
    void openSnippetPicker();
    void wrapSelectionWithTag();
    void insertSnippet(const std::string& content);
    bool advanceSnippet(bool forward);
    bool expandSnippetTrigger();
    bool snippetActive() const { return snippetActive_; }
    void endSnippet() { snippetActive_ = false; }
    void openColorSchemePicker();
    void openUiThemePicker();
    void updateUiThemeResults(const std::string& pattern);
    void customizeColorScheme();
    void applyUiThemeSetting();
    void setUiTheme(const std::string& value);
    void chooseUiThemeFile();
    void customizeUiTheme();
    void applyColorScheme(const std::string& path);
    void setLayoutColumns(size_t columns);
    void setLayoutGrid(size_t cols, size_t rows);
    void setMaxColumns(size_t columns);
    struct PaneRect { float l = 0, t = 0, r = 0, b = 0; };
    void layoutGrid(size_t groupCount, size_t& cols, size_t& rows) const;
    PaneRect paneRectFor(size_t group, size_t groupCount, float areaLeft, float areaRight, float areaTop, float areaBottom) const;
    size_t layoutCols_ = 0, layoutRows_ = 1;  // 0 columns means one row of side-by-side groups
    void focusGroup(size_t index);
    void focusNeighboringGroup(bool next);
    void moveFileToGroup(size_t index);
    void moveFileToNeighboringGroup(bool next);
    void newGroup();
    void closeGroup();
    struct BuildJob;
    void runBuild();
    void runBuildChoice(size_t choiceIndex);
    void cancelBuild();
    void openBuildPicker();
    void gotoDefinition();
    void gotoReference();
    void openIndexStatus();
    void commandGotoSymbolInProject() { openGotoWithPrefix("@@"); }
    void openLocation(const std::string& path, size_t line);
    void previousResult();
    bool openFindResultAtCursor();
private:
    void openGotoWithPrefix(const std::string& prefix);
    void recordJump();
    void applyJump(size_t index);
    size_t matchLengthAt(size_t pos) const;
    void selectMatch(size_t pos);
    void runFindInFiles();
    bool findPanelIsInFiles_ = false;
    float inputDragX_ = 0.f;   // x where the dragged field's text starts
    bool findEditorFocus_ = false;   // the editor has the keyboard even though the find panel is open
    int inputDrag_ = 0;   // 1 find field, 2 replace field, 3 command palette, 4 goto: a mouse drag is selecting text in it
    size_t markPos_ = std::string::npos;
    bool macroRecording_ = false, macroPlaying_ = false;
    std::vector<SDL_Event> macro_;
    std::deque<std::pair<std::string, std::string>> macroCommandQueue_;  // command name, args as JSON text
    nlohmann::json macroAsSublime() const;
    void queueSublimeMacro(const nlohmann::json& commands);
    void loadMacro();
    void indexFindResults();
    bool autoIndent_ = true, matchBrackets_ = true, matchTags_ = true, matchSelection_ = true;
    std::string caretStyle_ = "smooth";
    bool fadeFold_ = true, autoCompleteOn_ = true, acPending_ = false;
    int acDelayMs_ = 0;
    Uint32 acDueAt_ = 0;
    bool selBorder_ = false, copyEmpty_ = true, overwrite_ = false, moveToLimit_ = false, relNums_ = false, lineNumbers_ = true, highlightLine_ = true;
    std::string drawSpaces_ = "selection";   // draw_white_space: none, selection or all
    bool anySelection() const;
    bool caretWide_ = false, caretBlock_ = false, hidePointerTyping_ = false, pointerHidden_ = false;
    int caretBlinkMs_ = 500, scrollContextLines_ = 0;
    void loadCaretSettings();
    std::map<std::string, std::filesystem::file_time_type> knownFileTimes_;
    uint32_t lastExternalPoll_ = 0;
    size_t matchingBracketOf(size_t at) const;
    void drawEditorHighlights(float drawTextX, float textOriginY, float lineStep, float top, float bottom, size_t firstLine, size_t lastLine, float gutterRight, float editorRight);
    bool handleCommandShortcut(SDL_Keycode sym, Uint16 mod);
    void insertTextMulti(const std::string& text, bool distributeLines);
    void deleteMulti(bool forward);
    void moveAllCursors(int key, bool extend);
    void refreshProjectFileList();
    void updateFileResults(const std::string& query);
    void openGotoFile(const std::string& data);
    std::vector<std::string> projectFiles_;
    std::string projectFilesRoot_;
    uint32_t projectFilesAt_ = 0;
    size_t gotoPendingLine_ = 0;
    void refreshSidebarNode(SidebarNode& node);
    bool promptActive_ = false;
    std::string promptCaption_, findScopeDir_, findResultsRoot_;
    std::function<void(const std::string&)> promptCallback_;
    bool ensureSpellDictionary();
    void loadSpellSetting();
    std::vector<std::pair<size_t, size_t>> misspelledInLine(size_t line) const;
    void updateSpellSuggestionResults();
    void applySpellSuggestion(const std::string& choice);
    void updateDictionaryResults(const std::string& pattern);
    SpellChecker spell_;
    bool spellCheck_ = false;
    size_t spellWordStart_ = 0, spellWordEnd_ = 0;
    void createFromTemplate(const std::string& stem, const std::string& extension, const std::string& contents);
    void updatePackageFileResults(const std::string& pattern);
    void refreshDiffHunks(bool force);
    void drawModificationMarkers(float gutterRight, float textOriginY, float lineStep, float top, float bottom);
    bool inlineDiffShown(const DiffHunk& hunk) const;
    bool hunkHolds(const DiffHunk& hunk, size_t line) const;
    std::vector<DiffHunk> diffHunks_;
    std::vector<std::string> diffOldLines_;
    std::set<size_t> inlineDiffOpen_;   // changes shown in the text, by their first line in the text compared against
    uint32_t diffComputedAt_ = 0, diffVersion_ = 0;
    std::string diffKey_;               // what diffHunks_ was computed for
    // The text changes are measured against: the version git has staged, or the file as last saved outside a repository.
    struct DiffBase { std::string path, text; bool tracked = false; uint32_t version = 0; };
    std::shared_ptr<const DiffBase> diffBase_;
    std::mutex diffBaseMutex_;
    std::atomic<bool> diffBaseBusy_{false}, diffBaseStale_{true};
    void requestDiffBase();
    void updateEncodingResults(const std::string& query);
    void updateProjectResults(const std::string& pattern);
    std::string encodeForSave(const std::string& path, const std::string& utf8) const;
    // Works out how the bytes of a file just read are encoded (BOMs, then UTF-8, then the fallback_encoding setting) and
    // converts them to UTF-8. False when they are already UTF-8 or are binary; encodingName is the file's encoding otherwise.
    bool decodeOnOpen(const std::string& bytes, std::string& utf8, std::string& encodingName) const;
    // default_encoding and default_line_ending, for a file that is being saved for the first time.
    void applyNewFileDefaults(const std::string& path);
    std::map<std::string, std::string> fileEncodings_;
    std::string projectFile_;
    void rememberClipboardText(const std::string& text);
    void updatePasteHistoryResults(const std::string& pattern);
    std::vector<int> rulers_;
    int wrapColumn_ = 0;
    std::vector<std::string> clipHistory_;
    std::vector<std::vector<SelRange>> selectionHistory_, selectionRedo_;
    std::vector<SelRange> selectionSnapshot_;
    void loadSnippets();
    bool snippetScopeMatches(const std::string& scope) const;
    void updateSnippetResults(const std::string& pattern);
    void insertSnippetByIndex(size_t index);
    void selectSnippetStop();
    std::vector<SnippetDef> snippets_;
    uint32_t snippetsLoadedAt_ = 0;
    bool snippetActive_ = false;
    std::vector<std::vector<std::pair<size_t, size_t>>> snippetStops_;
    struct SnippetTransform { bool active = false; std::string regex, format, flags; };
    std::vector<std::vector<SnippetTransform>> snippetTransforms_;  // same shape as snippetStops_
    size_t snippetCurrent_ = 0, snippetFinal_ = 0, snippetBufSize_ = 0;
    void updateColorSchemeResults(const std::string& pattern);
    void loadSavedColorScheme();
    void startBuild(const nlohmann::json& spec, const std::string& label);
    void pollBuild();
    void appendToBuildTab(const std::string& chunk);
    void showBuildTab();
    void indexBuildResults();
    void updateProjectSymbolResults(const std::string& pattern);
    std::string indexKey();
    void startIndexing();
    void pollIndexing();
    bool indexProgress(std::string& text, float& part) const;
    void refreshGotoRows();
    void updateIndexStatusResults();
    void chooseIndexStatusRow();
    void settleDefinition();
    std::shared_ptr<const SymbolIndex> symbolIndex_;
    std::shared_ptr<IndexJob> indexJob_;
    uint32_t indexedAt_ = 0;
    bool indexStale_ = false;
    float indexLabelX_ = 0.f, indexLabelW_ = 0.f;
    std::string definitionWord_;   // Goto Definition waiting for the index, and where it was asked for
    std::pair<size_t, size_t> definitionFrom_{0, 0};
    void updateBuildPickerResults(const std::string& pattern);
    std::shared_ptr<BuildJob> buildJob_;
    std::string buildSystemName_, buildFileRegex_, buildWorkDir_;
    void openFindHit(size_t index);
    std::vector<std::pair<std::string, size_t>> findHits_;
    std::vector<std::pair<size_t, size_t>> findResultLines_;  // buffer line -> index into findHits_
    size_t findHitCursor_ = 0;
    std::string macroPath() const;
    std::string killRing_;
    std::string wordOrSelectionAtCursor() const;
    bool tabsVisible_ = true, statusBarVisible_ = true, distractionFree_ = false;
    bool dfSavedSidebar_ = false, dfSavedMinimap_ = false, dfSavedTabs_ = true, dfSavedStatus_ = true, dfSavedFullscreen_ = false, dfSavedWrap_ = false;
    float centeredColumn();
    void placeTextColumn();
    std::vector<std::pair<size_t, size_t>> jumpStack_;
    size_t jumpIndex_ = 0;
    Application() = default;
    bool init(int argc, char** argv);
    void shutdown();
    void initPaths();
    void loadRecentFiles();
    void saveRecentFiles() const;
    void rememberRecentFile(const std::string& path);
    bool loadSession();
    void saveSession(bool keepHot = false);
    void handleEvents();
    void update();
    void render();
    void updateTitle();
    void invalidateLineIndex() const { lineIndexDirty_ = true; ++textVersion_; }
    mutable uint64_t textVersion_ = 1;
    void rebuildLineIndex() const;
    size_t lineStart(size_t pos) const;
    size_t lineEnd(size_t pos) const;
    size_t lineStartForLine(size_t line) const;
    size_t lineOfPos(size_t pos) const;
    size_t totalLines() const;
    size_t colOfPos(size_t pos) const;
    void ensureLargeFileWindowForLine(size_t line);
    void insertAtCursor(const std::string& text);
    void deleteSelection();
    void insertText(const std::string& text);
    void findAllMatches();
    void ensureCursorVisible();
    void detectSyntax();
    void updateGitBranch();
    void pushUndo();
    void markSaved();
    std::string undoStoreFile(const std::string& path) const;
    void writeUndoStore(const TabBuffer& tab, const std::string& file) const;
    bool readUndoStore(TabBuffer& tab, const std::string& file) const;
    void restoreUndoFor(const std::string& path);
    void doUndo();
    void doRedo();
    void doReplace();
    void doReplaceAll();
    std::vector<std::string> replacementTexts(size_t first, size_t count) const;
    void toggleFindInSelection();
    std::string selectedTextOrLine() const;
    void copySelectionOrLine();
    void cutSelectionOrLine();
    void pasteClipboard(bool andIndent);
    void loadFolder(const std::string& path);
    bool buildSidebarNode(SidebarNode& node);
    void drawSidebar(class FontAtlas& font, float windowH, float titlebarH, float statusbarH);
    bool handleSidebarEvent(const SDL_Event& e, float windowH, float titlebarH, float statusbarH);
    void refreshPluginCommands();
    void executePluginCommand(int index);
    // tabs
    std::vector<TabBuffer> tabs_;
    std::vector<size_t> tabStack_;   // tabs by last visit while Ctrl+Tab is held, empty otherwise
    size_t tabStackPos_ = 0;
    uint64_t tabClock_ = 0;
    size_t activeTab_ = 0;
    std::vector<EditorGroup> editorGroups_;
    size_t activeGroup_ = 0;
    void saveCurrentTab();
    void loadTab(size_t index);
    void normalizeEditorGroups();
    void collapseEditorGroupsTo(size_t tabIndex);
    void addEditorGroupForTab(size_t tabIndex);
    void closeTabNow(size_t index);
    bool importDetachedTabFromFile(const std::string& path);
    void loadMoreBinaryText();
    bool detachTabToExistingWindow(size_t index);
    void drawTabBar(class FontAtlas& font, float windowW, float titlebarH);
    bool handleTabBarEvent(const SDL_Event& e, float windowW, float titlebarH);
    float tabBarH_ = 35.f;
    float tabChevronX_ = 0.f;
    SDL_Window* window_ = nullptr;
    SDL_GLContext glContext_ = nullptr;
    SDL_Cursor* sidebarResizeCursor_ = nullptr;
    SDL_Cursor* textCursor_ = nullptr;
    void* nativeWindowHandle_ = nullptr;
    AppPaths paths_;
    bool running_ = true, dirty_ = false, binaryView_ = false;
    uintmax_t binaryFileSize_ = 0, binaryLoadedBytes_ = 0;
    bool pluginHostStartPending_ = false;
    bool syntaxLibraryApplied_ = false;
    bool syntaxDirty_ = true;
    std::string textBuffer;
    mutable bool lineIndexDirty_ = true; mutable size_t lineIndexSize_ = 0;
    mutable std::vector<size_t> lineStarts_{0};
    std::string openFilePath_;
    std::string openFile_ = "untitled";
    std::vector<SelRange> selections_;
    float desiredCursorX_ = -1.f;
    float scrollY_ = 0.f;
    float scrollX_ = 0.f;
    float maxLineWidth_ = 0.f;
    bool maxLineWidthDirty_ = true;
    bool largeFileGuarded_ = false;
    uintmax_t largeFileSize_ = 0;
    size_t largeFileTotalLines_ = 0;
    size_t largeFileWindowFirstLine_ = 0;
    std::vector<uintmax_t> largeFileLineOffsets_;
    uint64_t largeFileWindowStartByte_ = 0;
    uint64_t largeFileWindowEndByte_ = 0;
    std::shared_ptr<FileBackedBuffer> largeFileBuffer_;
    bool selecting_ = false;
    bool dragTextPending_ = false, dragTextActive_ = false;
    size_t dragSelA_ = 0, dragSelB_ = 0;
    int dragStartX_ = 0, dragStartY_ = 0;
    void moveActiveTab(int delta);
    void autoScrollSelectionDrag();
    int clickUnit_ = 1;
    size_t clickLo_ = 0, clickHi_ = 0;
    bool minimapDragging_ = false;
    bool minimapPendingJump_ = false;
    float minimapDragStartY_ = 0.f;
    float minimapDragStartScrollY_ = 0.f;
    float minimapPendingJumpY_ = 0.f;
    bool minimapVisible_ = true;
    bool fullscreen_ = false;
    bool borderlessMaximized_ = false;
    int restoreWindowX_ = 0, restoreWindowY_ = 0, restoreWindowW_ = 0, restoreWindowH_ = 0;
    bool scrollbarHovered_ = false;
    bool scrollbarDragging_ = false;
    bool horizontalScrollbarHovered_ = false;
    bool horizontalScrollbarDragging_ = false;
    float scrollbarDragOffset_ = 0.f;
    float horizontalScrollbarDragOffset_ = 0.f;
    int mouseX_ = 0, mouseY_ = 0;
    bool autoScrollActive_ = false;
    bool columnDragging_ = false, columnMoved_ = false;
    float columnStartX_ = 0.f, columnStartY_ = 0.f;
    size_t columnStartRow_ = 0;
    bool handleMiddleColumnSelect(const SDL_Event& e);
    size_t textOffsetAt(float x, float y, int& zone);
    int hoverLastX_ = -1, hoverLastY_ = -1;
    uint32_t hoverSince_ = 0;
    bool hoverSent_ = false;
    void pollPluginHover();
    float autoScrollAnchorX_ = 0.f, autoScrollAnchorY_ = 0.f;
    uint32_t autoScrollLastTick_ = 0;
    float tabScrollX_ = 0.f;
    size_t tabScrollEnsured_ = (size_t)-1;
    bool tabDropdownOpen_ = false;
    int tabDropdownHover_ = -1;
    bool tabContextOpen_ = false;
    int tabContextHover_ = -1;
    size_t tabContextIndex_ = 0;
    float tabContextX_ = 0.f, tabContextY_ = 0.f;
    bool sidebarVisible_ = false;
    bool sidebarResizing_ = false, sidebarDividerHover_ = false;
    uint32_t sidebarRefreshAt_ = 0;
    bool sidebarScrollbarDragging_ = false;
    bool sidebarHScrollbarDragging_ = false;
    float sidebarScrollbarDragStartY_ = 0.f;
    float sidebarScrollbarDragStartScrollY_ = 0.f;
    float sidebarHScrollbarDragStartX_ = 0.f;
    float sidebarHScrollbarDragStartScrollX_ = 0.f;
    float sidebarWidth_ = 200.f;
    float sidebarScrollY_ = 0.f;
    float sidebarScrollX_ = 0.f;
    float sidebarContentH_ = 0.f;
    float sidebarContentW_ = 0.f;
    std::string sidebarRoot_;
    SidebarNode sidebarTree_;
    std::vector<SidebarNode> extraFolders_;  // folders after the first in a multi-folder project
    ExcludeRules projectExtraRules_;                                   // exclude patterns from the project's own settings
    std::vector<std::pair<std::string, ExcludeRules>> folderExtraRules_;   // ... and from each folder entry, keyed by folder path
public:
    // The settings' exclude patterns plus whatever the open project adds for the folder `path` is in.
    ExcludeRules excludeRulesFor(const std::string& path) const;
private:
    std::vector<SidebarNode*> sidebarRoots();
    std::vector<std::string> projectRoots();
    void addFolderToProject(const std::string& path);
    void removeFolderFromProject(const std::string& path);
    bool editorContextOpen_ = false;
    int editorContextHover_ = -1;
    float editorContextX_ = 0.f, editorContextY_ = 0.f;
    std::vector<SidebarMenuItem> editorContextItems_;
    bool sidebarContextOpen_ = false;
    int sidebarContextHover_ = -1;
    float sidebarContextX_ = 0.f, sidebarContextY_ = 0.f;
    SidebarNode sidebarContextNode_;
    std::vector<SidebarMenuItem> sidebarContextItems_;
    std::atomic<bool> sidebarWatchRunning_{false};
    std::atomic<bool> sidebarRefreshPending_{false};
    std::vector<UndoStep> undoStack_, redoStack_;
    bool snapshotMode_ = false;   // drawing offscreen: popups stay inside the main frame
    bool noSession_ = false;   // self-test runs must not write the session
    size_t savedHash_ = 0;   // hash of the text as last saved or loaded; undo back to it clears the modified flag
    std::chrono::milliseconds undoWindow_{500};
    FindState find_;
    int findFocus_ = 0;
    GotoState goto_;
    enum GotoMode { Files, Symbols, Lines, Words, ProjectSymbols, Builds, ColorSchemes, Snippets, PasteHistory, Encodings, Projects, PackageFiles, SpellSuggest, Dictionaries, UiThemes, Fonts, IndexStatus } gotoMode_ = Files;
    void updateGotoResults();
    CommandPaletteState commandPalette_;
    std::string pluginStatusText_;
    uint32_t pluginStatusUntil_ = 0;
    void updateCommandPalette();
    void executePaletteCommand(int commandIndex);
    // autocomplete
    bool acActive_ = false;
    std::vector<std::string> acItems_;
    int acSelected_ = 0;
    std::string acPrefix_;
    bool acMember_ = false;   // the caret follows a '.', so plugin completions apply with a short or empty prefix
    size_t acPrefixStart_ = 0;
    void updateAutocomplete();
    std::vector<std::string> acDocHref_;   // parallel to acItems_: a plugin command link that shows the item's documentation
    std::string acDocShownFor_;            // the item the documentation was last requested for
    std::string acDocPending_; uint32_t acDocPendingSince_ = 0;
    void pollCompletionDoc();
    std::vector<std::string> acInsert_;  // parallel to acItems_: text to insert for plugin completions, empty for plain words
    void requestPluginCompletions();
    void applyPluginCompletions(const nlohmann::json& j);
    void acceptAutocomplete();
    std::set<std::pair<int,int>> foldedRegions_;
    void toggleFold(size_t line);
    bool isFolded(size_t line) const;
    bool isFoldStart(size_t line) const;
    bool isFoldableLine(size_t line) const;
    size_t findFoldEnd(size_t startLine) const;
    void foldAll();
    void unfoldAll();
    bool pendingCtrlK_ = false;
    std::string pendingChordKey_;
    // bookmarks
    std::set<int> bookmarks_;
    // split view
    bool splitActive_ = false;
    size_t splitTab_ = 0;
    float splitDividerPos_ = 0.5f;
    bool splitDragging_ = false;
    bool splitFocusRight_ = false;
    float splitScrollY_ = 0.f;
    std::vector<SelRange> splitSelections_;
    // diff view
    bool diffActive_ = false;
    std::vector<std::pair<size_t,size_t>> diffAdded_, diffRemoved_, diffChanged_;
    // tab drag
    bool tabDragging_ = false, tabDragPending_ = false;
    size_t tabDragIndex_ = 0;
    size_t tabHoverIndex_ = (size_t)-1;
    float tabDragStartX_ = 0.f, tabDragStartY_ = 0.f;
    bool tabDropPreview_ = false;
    uint32_t tabDropPreviewTick_ = 0;
    std::string tabDropPreviewLabel_;
    float tabDropPreviewX_ = -1.f;
    float tabDragOffsetX_ = 0.f;
    // word wrap
    bool wordWrap_ = false;
    // screen rows (see ApplicationRows.cpp): one line can take several, or none while it is folded away
    struct TextRow { size_t line = 0, start = 0, end = 0; float indent = 0.f; bool first = true, last = true; int removed = -1; };   // removed: index into diffOldLines_
    struct EditorArea { float paneRight = 0, left = 0, top = 0, right = 0, bottom = 0, textX = 0, originY = 0; };   // the active pane; originY is where the first row starts
    using RowKey = std::tuple<size_t, uint64_t, size_t, float, float, std::set<std::pair<int,int>>, std::set<size_t>, uint32_t>;
    std::vector<TextRow> rows_;   // empty while every line is exactly one row
    std::vector<size_t> rowOfLine_;
    RowKey rowsKey_{};
    std::string marksText_;       // the text foldedRegions_ and bookmarks_ were last matched to
    size_t marksTab_ = std::string::npos;
    uint64_t marksVersion_ = 0;
    static std::vector<size_t> wrapBreaks(std::string_view line, float width, float& indent);
    EditorArea editorArea();
    float wrapWidth();
    void trackLineMarks();
    void syncRows();
    size_t rowCount() const;
    TextRow rowAt(size_t index) const;
    size_t rowOfLine(size_t line) const;
    size_t rowOfPos(size_t pos) const;
    float xInRow(const TextRow& row, size_t pos) const;
    size_t posInRow(const TextRow& row, float x) const;
    size_t rowAtY(float y);
    size_t posAtPoint(float x, float y);
    size_t stepRows(size_t pos, long delta, float& x);
    size_t skipFold(size_t pos, bool forward) const;
    std::pair<float, float> foldPill(const TextRow& row) const;
    float maxScrollY();
    // box/column selection
    bool boxSelActive_ = false;
    int boxSelStartLine_ = 0, boxSelStartCol_ = 0;
    int boxSelEndLine_ = 0, boxSelEndCol_ = 0;
    // auto pair
    bool autoPair_ = true;
    bool scrollPastEnd_ = true;
    bool inOsDialog_ = false;
    std::vector<int> lineIndents_;
    bool indentsDirty_ = true;
    std::vector<float> solidVerts_;
    bool debugFpsVisible_ = false;
    uint64_t fpsLastCounter_ = 0;
    float fpsSmoothedMs_ = 0.f;
    uint32_t cursorLastInputTicks_ = 0;
    bool consoleOpen_ = false;
    std::string consoleBuffer_;
    float consoleScrollY_ = 0.f;
    float consoleH_ = 150.f;
    bool consoleResizing_ = false;
    size_t consoleLogReadPos_ = 0;
    void pollConsoleLog();
    PluginQuickPanelState pluginQuickPanel_;
    PluginInputPanelState pluginInputPanel_;
    std::set<std::string> handledPluginRequests_;
    std::set<int> closedPluginViewIds_;
    std::string pendingPluginCommand_;
    uint32_t pendingPluginCommandTicks_ = 0;
    bool pollPluginBridge();   // false when no request was waiting
    std::string pluginEventKey(size_t tabIndex) const;
    void firePluginEvent(const char* event, const std::string& key, bool withContent);
    void firePluginEvent(const char* event, bool withContent = false);
    void pollPluginEvents();
    void firePluginWindowEvent(const char* event);
    // pre-warmed spare window (see ApplicationWarm.cpp)
    bool warmIdle_ = false;
    // One main window takes files from later launches (`moreno_text file`, double-clicks in Explorer) instead of each opening a window.
    bool primaryInstance_ = false;
    uint32_t openRequestPollAt_ = 0;
    bool forwardToRunningInstance(int argc, char** argv);   // true when another window took the files and this process should exit
    void pollOpenRequests();
    bool showWindowPending_ = true;
    uint32_t activeAt_ = 0;   // when something last happened; the loop slows down once this is a second old
    unsigned long warmOwnerPid_ = 0;
    uint32_t warmLastPoll_ = 0, warmLastOwnerCheck_ = 0, warmNextSpareCheck_ = 0;
    void ensureWarmSpare();
    bool claimWarmSpare(const std::string& handoff, int x, int y);
    void pollWarmSpare();
    void removeWarmFiles();
    void markWarmReady();
    void activateWarmSpare(const std::string& handoff, int x, int y);
    struct PluginStartResult { bool anyScripts = false; std::vector<PluginPaletteCommand> commands; };
    std::future<PluginStartResult> pluginStartFuture_;
    void startPluginsAsync();
    void pollPluginStart();
    bool pluginQueryContext(const std::string& key, const std::string& op, const nlohmann::json& operand, bool matchAll);
    std::map<std::string, std::pair<uint32_t, bool>> pluginContextCache_;
    uint32_t pluginContextDownUntil_ = 0;
    void handlePluginRpc(const std::string& type, const nlohmann::json& j);
    struct PluginRegionSet { std::vector<std::pair<size_t, size_t>> ranges; int flags = 0; float r = 0.f, g = 0.f, b = 0.f; std::string icon; };
    struct PluginPhantom { size_t offset = 0; std::string text; };
    std::map<std::string, std::vector<PluginPhantom>> pluginPhantoms_;  // tab key -> phantoms
    struct PopupLink { std::string text, href; float x0 = 0, y0 = 0, x1 = 0, y1 = 0; };
    struct PluginPopup { bool active = false; bool forCompletion = false; std::string key; size_t offset = 0; std::vector<std::string> lines; uint32_t shownAt = 0; std::vector<PopupLink> links; } pluginPopup_;
    bool handlePopupClick(float x, float y);
    void applyPluginPhantoms(const nlohmann::json& j);
    void applyPluginPopup(const nlohmann::json& j);
    void applyPluginGoto(const nlohmann::json& j, bool byPath);
    void drawPluginPhantoms(float drawTextX, float textOriginY, float lineStep, float top, float bottom, size_t firstLine, size_t lastLine, float clipLeft, float clipRight);
    void drawPluginGutterIcons(float gutterRight, float textOriginY, float lineStep, float top, float bottom, size_t firstLine, size_t lastLine);
    void drawPluginPopup(float drawTextX, float textOriginY, float lineStep, float fww, float fwh);
    std::map<std::string, std::map<std::string, PluginRegionSet>> pluginRegions_;  // tab key -> region name -> regions
    void applyPluginRegions(const nlohmann::json& j);
    int applyPluginViewEdit(const nlohmann::json& j);
    bool pluginEventsChecked_ = false, pluginEventsEnabled_ = false;
    std::string pluginActiveKey_;
    std::set<std::string> pluginSeenKeys_;
    size_t pluginTextHash_ = 0;
    std::vector<SelRange> pluginSelections_;
    uint32_t lastPluginEventPoll_ = 0;
    unsigned pluginEventSeq_ = 0;
    void finishPluginQuickPanel(int index);
    void finishPluginInputPanel(bool accepted);
    bool sendPluginViewTextCommand(const std::string& commandName, const std::string& characters);
    bool sendPluginViewWindowCommand(const std::string& commandName);
    void notifyPluginViewClosed(int id);
    bool writePluginViewCommandRequest(const std::string& type, const std::string& commandName, const std::string& characters);
    void computeLineIndents();
    void computeMaxLineWidth();
    bool useTabs_ = false;
    int tabSize_ = 2;
    int fontSize_ = 12;
    int sidebarFontSize_ = 12;
    int tabFontSize_ = 12;
    bool fontBold_ = true;
    struct UiColor { float r, g, b, a; };
    UiColor accentColor_{0.306f, 0.788f, 0.690f, 1.f};
    std::string gitBranch_;
    GitStatus::Map gitStatus_;                      // sidebar marks: path -> M/A/D/R/?/U
    mutable std::mutex gitStatusMutex_;
    std::atomic<bool> gitStatusBusy_{false};
    uint32_t gitStatusAt_ = 0;
    void refreshGitStatus();
    char gitStateFor(const std::string& path) const;   // 0 when the path is clean or not in a repository
    std::mutex gitBranchMutex_;
    std::atomic<bool> gitBranchBusy_{false};
    std::vector<std::string> closedTabStack_;
    std::vector<std::string> recentFiles_;
    std::vector<PluginPaletteCommand> pluginCommands_;
    bool closeConfirmOpen_ = false;
    size_t closeConfirmIndex_ = 0;
    static constexpr size_t kHotLimit = 8u * 1024u * 1024u;   // unsaved text above this size is not kept between runs
    bool quitting_ = false;             // the close confirmation is being shown because of quit()
    std::set<size_t> quitDiscard_;      // tabs answered with Don't Save while closing or quitting
    std::vector<size_t> closing_;       // tabs to close once every answer is in
    size_t closeReturn_ = 0;            // the tab to go back to after asking
    enum class CloseAnswer { Save, Discard, DiscardAll, Cancel };
    struct CloseConfirmLayout {
        struct Button { CloseAnswer answer; const char* label; float x, w; };
        float mw, mh, mx, my, by, bh;
        std::string prompt;
        std::vector<Button> buttons;
    };
    CloseConfirmLayout closeConfirmLayout(float windowW, float windowH);
    std::vector<size_t> unsavedToAsk() const;
    bool askNext();
    void closeNext();
    void cancelClose();
    void answerClose(CloseAnswer answer);
    std::string menuStyle_ = "icon";
    // popup window
    SDL_Window* popupWin_ = nullptr;
    float popupMainX_ = 0.f, popupMainY_ = 0.f, popupMainW_ = 0.f, popupMainH_ = 0.f;
    int popupScreenX_ = 0, popupScreenY_ = 0;
    bool deferPopupDraw_ = false;
    void ensurePopupWindow();
    void renderPopupToWindow(int x, int y, int w, int h);
    void hidePopupWindow();
    void shapePopupWindowForMenu();
    void clearPopupWindowShape();
    std::string commentToken() const;
    void ensureWordSel();
    // auto pair
    void handleAutoPair(const char* text);
    void convertIndentation(bool toSpaces);
    void closeAllPopups();
    void guessIndent();
    void notifySyntaxEdit(size_t startByte, size_t oldEndByte, size_t newEndByte);
    StatusPopup statusPopup_ = StatusPopup::None;
    int popupSelected_ = 0;
    int popupScroll_ = 0;
    float popupX_ = 0, popupY_ = 0;
    int syntaxLangIndex_ = -1;
    static const char* syntaxLanguages[];
    static constexpr int syntaxLangCount = 44;
    Titlebar* titlebar_ = nullptr;
    Gutter* gutter_ = nullptr;
    Minimap* minimap_ = nullptr;
    StatusBar* statusbar_ = nullptr;
    SyntaxHighlighter* syntax_ = nullptr;
    friend SDL_HitTestResult hitTestCallback(SDL_Window*, const SDL_Point*, void*);
};
