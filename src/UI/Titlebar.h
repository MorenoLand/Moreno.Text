#pragma once
#include <SDL2/SDL.h>
#include <string>
#include <algorithm>
#include <vector>
#include <functional>

struct TitlebarMenuItem {
    std::string label;
    std::string shortcut;
    std::function<void()> action;
    bool separator = false;
    int submenu = -1;
    std::vector<TitlebarMenuItem> children;  // a nested flyout; the item itself has no action
};

struct TitlebarButton {
    float x, y, w, h;
    enum Type { CLOSE, MAXIMIZE, MINIMIZE, MENU } type;
    bool hovered = false;
};

class Titlebar {
public:
    Titlebar() = default;
    void init(int windowWidth);
    void layout(int windowWidth);
    void appendSolidRects(std::vector<float>& verts);
    void drawForeground(class FontAtlas& font);
    void draw(class FontAtlas& font, float r, float g, float b, float a);
    bool handleEvent(const SDL_Event& e, SDL_Window* window);
    float height() const { return height_; }
    void setShown(bool shown, int windowWidth) { height_ = shown ? 30.f : 0.f; closeMenu(); layout(windowWidth); }
    bool isCustom() const { return custom_; }
    void setCustom(bool c) { custom_ = c; }
    void setTitle(const std::string& t) { title_ = t; }
    void setMenuVisible(bool visible) { menuVisible_ = visible; }
    SDL_HitTestResult hitTest(int mx, int my, SDL_Window* window);
    bool isMenuOpen() const { return menuOpen_; }
    void closeMenuPopup() { closeMenu(); }
    void deferMenuDraw() { menuDeferred_ = true; }
    void getMenuBounds(float& x, float& y, float& w, float& h) const;
    std::vector<SDL_Rect> menuPanelsInPopup(class FontAtlas& font) const;
    void getMenuPanelRects(class FontAtlas& font, int windowW, int windowH, SDL_Rect& mainRect, SDL_Rect& submenuRect, bool& hasSubmenu) const;
    // Where the nested flyout for the hovered item goes, relative to the popup window origin like getMenuPanelRects.
    bool getMenuFlyoutRect(class FontAtlas& font, SDL_Rect& rect) const;
    void getMenuPopupBounds(class FontAtlas& font, float& x, float& y, float& w, float& h) const;
    void drawMenuPopup(FontAtlas& font, float ox, float oy);
    bool isSinglePanelMenu() const { return barMode_ && !currentFlyout(); }
private:
    float height_ = 30.f;
    float buttonSize_ = 46.f;
    float resizeEdge_ = 6.f;
    TitlebarButton buttons_[4];
    bool dragging_ = false;
    bool custom_ = true;
    int dragStartX_ = 0, dragStartY_ = 0;
    int winStartX_ = 0, winStartY_ = 0;
    std::string title_ = "Moreno Text";
    unsigned int iconTex_ = 0;
    int iconW_ = 0, iconH_ = 0;
public:
    unsigned int iconTexture() const { return iconTex_; }
    float iconWidth() const { return static_cast<float>(iconW_); }
    float iconHeight() const { return static_cast<float>(iconH_); }
private:
    void updateButtonPositions(int windowWidth);
    bool menuOpen_ = false;
    int menuHovered_ = -1;
    int submenuOpen_ = -1;
    int submenuHovered_ = -1;
    int menuScroll_ = 0;
    bool menuDeferred_ = false;
    float lastMenuX_ = 0.f, lastMenuY_ = 0.f, lastMenuW_ = 150.f, lastMenuH_ = 0.f;
    float lastSubmenuX_ = 0.f, lastSubmenuY_ = 0.f, lastSubmenuW_ = 0.f, lastSubmenuH_ = 0.f;
    bool lastHasSubmenu_ = false;
    float lastRecentX_ = 0.f, lastRecentY_ = 0.f, lastRecentW_ = 0.f, lastRecentH_ = 0.f;
    bool lastHasRecent_ = false;
    int recentHovered_ = -1;
    std::vector<TitlebarMenuItem> menuItems_;
    std::vector<std::vector<TitlebarMenuItem>> submenus_;
    void buildMenu();
    void nestMenuItems(std::vector<TitlebarMenuItem>& items, const std::string& first, const std::string& last, const std::string& group);
    const std::vector<TitlebarMenuItem>* currentFlyout() const;
    mutable std::vector<TitlebarMenuItem> recentFlyout_;
    int flyoutScroll_ = 0;
    int flyoutOwner_ = -2;
    static int maxFlyoutRows();
    int flyoutRows(size_t count) const { return static_cast<int>(std::min<size_t>(count, static_cast<size_t>(maxFlyoutRows()))); }
    int flyoutFirstRow(size_t count);
    static bool opensFlyout(const TitlebarMenuItem& item) { return !item.children.empty() || (item.label == "Open Recent"); }
    void closeMenu() { menuOpen_ = false; menuHovered_ = -1; submenuOpen_ = -1; submenuHovered_ = -1; barMode_ = false; barOpen_ = -1; }
    // The optional menu bar (menu_visible): the top-level menus laid out along the title bar. A menu opened from it shows only
    // its dropdown (barMode_), anchored under its label, instead of the logo button's vertical list.
    std::vector<float> barX_, barW_;
    float barRight_ = 36.f;
    int barHovered_ = -1, barOpen_ = -1;
    bool barMode_ = false, menuVisible_ = false;
    float barAnchorX_ = 0.f;
    int barIndexAt(int mx, int my) const;
    void openBarMenu(int index);
    // The build button sits left of the window buttons and runs the current build system.
    float buildX_ = 0.f, buildW_ = 34.f;
    bool buildHovered_ = false;
    bool overBuild(int mx, int my) const { return my >= 0 && my < static_cast<int>(height_) && mx >= static_cast<int>(buildX_) && mx < static_cast<int>(buildX_ + buildW_); }
    void drawMenu(class FontAtlas& font);
    bool handleMenuEvent(const SDL_Event& e);
};
