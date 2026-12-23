// Pictures open as pictures. The bytes stay one command away, and any file can be shown as bytes.
#include "Core/Application.h"
#include "Renderer/GLRenderer.h"
#include "Theme/UiTheme.h"
#include "UI/Titlebar.h"
#include "UI/StatusBar.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include <stb_image.h>

#ifdef None
#undef None
#endif

namespace fs = std::filesystem;

extern GLuint gl_vao();
extern GLuint gl_vbo();

bool Application::isImagePath(const std::string& path) {
    std::string ext = fs::path(path).extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const std::set<std::string> known = {".png", ".jpg", ".jpeg", ".gif", ".bmp", ".tga", ".psd", ".pgm", ".ppm"};
    return known.count(ext) > 0;
}

// The picture for `path`, decoded the first time it is asked for. Null when it can't be read or its bytes were asked for.
Application::ImageView* Application::imageFor(const std::string& path, bool binary) {
    if (!binary || path.empty() || hexPaths_.count(path) || !isImagePath(path)) return nullptr;
    std::error_code ec;
    const auto stamp = fs::last_write_time(path, ec);
    ImageView& image = images_[path];
    if (image.loaded && image.stamp == stamp) return image.texture ? &image : nullptr;
    if (image.texture) glDeleteTextures(1, &image.texture);
    image.texture = 0; image.loaded = true; image.stamp = stamp;
    std::ifstream in(path, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    int width = 0, height = 0, channels = 0;
    const auto* data = reinterpret_cast<const stbi_uc*>(bytes.data());
    GLint limit = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &limit);
    if (bytes.size() > static_cast<size_t>(INT32_MAX) || !stbi_info_from_memory(data, static_cast<int>(bytes.size()), &width, &height, &channels) || width > limit || height > limit) return nullptr;
    stbi_uc* pixels = stbi_load_from_memory(data, static_cast<int>(bytes.size()), &width, &height, &channels, 4);
    if (!pixels) return nullptr;
    glGenTextures(1, &image.texture);
    glBindTexture(GL_TEXTURE_2D, image.texture);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindTexture(GL_TEXTURE_2D, 0);
    stbi_image_free(pixels);
    image.width = width; image.height = height;
    return &image;
}

float Application::imageZoom(const ImageView& image, float width, float height) {
    if (image.zoom > 0.f) return image.zoom;
    const float pad = 32.f;   // fitted: never larger than its own size
    return std::min({1.f, std::max(1.f, width - pad) / static_cast<float>(image.width), std::max(1.f, height - pad) / static_cast<float>(image.height)});
}

void Application::drawImage(ImageView& image, float left, float top, float right, float bottom, float windowH) {
    std::vector<float> v;
    auto rect = [&](float x0, float y0, float x1, float y1, const ThemeColor& c) { v.insert(v.end(), {x0,y0,0,0,c.r,c.g,c.b,1, x0,y1,0,0,c.r,c.g,c.b,1, x1,y1,0,0,c.r,c.g,c.b,1, x0,y0,0,0,c.r,c.g,c.b,1, x1,y1,0,0,c.r,c.g,c.b,1, x1,y0,0,0,c.r,c.g,c.b,1}); };
    const bool light = UiTheme::instance().isLight();
    auto grey = [](float level) { return ThemeColor{level, level, level, 1.f}; };
    rect(left, top, right, bottom, light ? grey(0.93f) : grey(0.13f));
    const float zoom = imageZoom(image, right - left, bottom - top), w = image.width * zoom, h = image.height * zoom;
    const float spareX = std::max(0.f, (w - (right - left)) * 0.5f + 16.f), spareY = std::max(0.f, (h - (bottom - top)) * 0.5f + 16.f);
    image.panX = std::clamp(image.panX, -spareX, spareX); image.panY = std::clamp(image.panY, -spareY, spareY);
    if (w <= right - left) image.panX = 0.f;
    if (h <= bottom - top) image.panY = 0.f;
    const float x = std::round((left + right - w) * 0.5f + image.panX), y = std::round((top + bottom - h) * 0.5f + image.panY);
    const float x0 = std::max(left, x), y0 = std::max(top, y), x1 = std::min(right, x + w), y1 = std::min(bottom, y + h), cell = 10.f;
    for (float cy = y + std::floor((y0 - y) / cell) * cell; cy < y1; cy += cell)
        for (float cx = x + std::floor((x0 - x) / cell) * cell; cx < x1; cx += cell) {
            const bool odd = (static_cast<long>(std::round((cx - x) / cell)) + static_cast<long>(std::round((cy - y) / cell))) % 2 != 0;
            rect(std::max(cx, x0), std::max(cy, y0), std::min(cx + cell, x1), std::min(cy + cell, y1), light ? grey(odd ? 0.88f : 1.f) : grey(odd ? 0.24f : 0.30f));
        }
    GLRenderer::drawSolid(v);
    const float quad[] = {x,y,0,0,1,1,1,1, x,y+h,0,1,1,1,1,1, x+w,y+h,1,1,1,1,1,1, x,y,0,0,1,1,1,1, x+w,y+h,1,1,1,1,1,1, x+w,y,1,0,1,1,1,1};
    glEnable(GL_SCISSOR_TEST);
    GLRenderer::scissor(left, windowH - bottom, right - left, bottom - top);
    GLRenderer::setDrawMode(1);
    glBindVertexArray(gl_vao()); glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_DYNAMIC_DRAW);
    glBindTexture(GL_TEXTURE_2D, image.texture);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glBindTexture(GL_TEXTURE_2D, 0); glBindVertexArray(0);
    GLRenderer::setDrawMode(0);
    glDisable(GL_SCISSOR_TEST);
}

std::string Application::imageSummary(const ImageView& image, float width, float height) const {
    return std::to_string(image.width) + " x " + std::to_string(image.height) + "    " + std::to_string(static_cast<int>(std::lround(imageZoom(image, width, height) * 100.f))) + "%";
}

// Scrolling moves the picture, Ctrl+scroll and Ctrl +/- zoom, Ctrl+0 or a double click switches between fitted and full size.
bool Application::handleImageEvent(const SDL_Event& e, float left, float top, float right, float bottom) {
    ImageView* image = imageFor(openFilePath_, binaryView_);
    if (!image) { imageDragging_ = false; return false; }
    auto inside = [&](int x, int y) { return static_cast<float>(x) >= left && static_cast<float>(x) < right && static_cast<float>(y) >= top && static_cast<float>(y) < bottom; };
    auto zoomTo = [&](float zoom, float atX, float atY) {
        const float before = imageZoom(*image, right - left, bottom - top), cx = atX - (left + right) * 0.5f, cy = atY - (top + bottom) * 0.5f;
        image->zoom = std::clamp(zoom, 0.02f, 64.f);
        image->panX = cx - (cx - image->panX) * image->zoom / before;
        image->panY = cy - (cy - image->panY) * image->zoom / before;
    };
    const float current = imageZoom(*image, right - left, bottom - top), midX = (left + right) * 0.5f, midY = (top + bottom) * 0.5f;
    auto toggleFit = [&](float x, float y) { if (image->zoom > 0.f) { image->zoom = 0.f; image->panX = image->panY = 0.f; } else zoomTo(1.f, x, y); };
    if (e.type == SDL_MOUSEWHEEL && inside(mouseX_, mouseY_)) {
        const SDL_Keymod mod = SDL_GetModState();
        if (mod & KMOD_CTRL) zoomTo(current * std::pow(1.2f, static_cast<float>(e.wheel.y)), static_cast<float>(mouseX_), static_cast<float>(mouseY_));
        else if (mod & KMOD_SHIFT) image->panX += e.wheel.y * 60.f;
        else { image->panY += e.wheel.y * 60.f; image->panX -= e.wheel.x * 60.f; }
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == 1 && inside(e.button.x, e.button.y)) {
        if (e.button.clicks == 2) toggleFit(static_cast<float>(e.button.x), static_cast<float>(e.button.y)); else imageDragging_ = true;
        return true;
    }
    if (e.type == SDL_MOUSEBUTTONUP && imageDragging_) { imageDragging_ = false; return true; }
    if (e.type == SDL_MOUSEMOTION && imageDragging_) { image->panX += e.motion.xrel; image->panY += e.motion.yrel; return true; }
    if (e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) && !(e.key.keysym.mod & (KMOD_ALT | KMOD_SHIFT))) {
        const auto sym = e.key.keysym.sym;
        if (sym == SDLK_EQUALS || sym == SDLK_KP_PLUS) { zoomTo(current * 1.25f, midX, midY); return true; }
        if (sym == SDLK_MINUS || sym == SDLK_KP_MINUS) { zoomTo(current / 1.25f, midX, midY); return true; }
        if (sym == SDLK_0 || sym == SDLK_KP_0) { toggleFit(midX, midY); return true; }
    }
    return false;
}

// Switches the current file between its bytes and its normal view.
void Application::toggleHexView() {
    if (openFilePath_.empty()) return;
    if (dirty_) { pluginStatusText_ = "Save the file first"; pluginStatusUntil_ = SDL_GetTicks() + 3000; return; }
    if (!hexPaths_.erase(openFilePath_)) hexPaths_.insert(openFilePath_);
    if (!isImagePath(openFilePath_)) revertFile();
}
