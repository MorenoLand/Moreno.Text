#pragma once
// Antialiased shapes for the window chrome. Every shape is plain triangles in the solid-color vertex layout
// (x, y, u, v, r, g, b, a) with a half-pixel feather on its outline, so it can go in any existing solid batch.
#include "Theme/UiTheme.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace Shapes {

struct Point { float x, y; };

inline void vertex(std::vector<float>& v, Point p, const ThemeColor& c, float a) { v.insert(v.end(), {p.x, p.y, 0.f, 0.f, c.r, c.g, c.b, a}); }

inline void rect(std::vector<float>& v, float x0, float y0, float x1, float y1, const ThemeColor& c, float a = 1.f) {
    if (x1 <= x0 || y1 <= y0) return;
    vertex(v, {x0, y0}, c, a); vertex(v, {x0, y1}, c, a); vertex(v, {x1, y1}, c, a);
    vertex(v, {x0, y0}, c, a); vertex(v, {x1, y1}, c, a); vertex(v, {x1, y0}, c, a);
}

// Fills a clockwise outline that is star-shaped around `center`. The edge fades from `inner` px inside the outline
// to `outer` px outside it, which gives antialiasing at half a pixel and a soft shadow at larger values.
inline void fill(std::vector<float>& v, const std::vector<Point>& outline, Point center, const ThemeColor& c, float a, float inner = 0.5f, float outer = 0.5f) {
    const size_t n = outline.size();
    if (n < 3) return;
    std::vector<Point> in(n), out(n);
    for (size_t i = 0; i < n; ++i) {
        Point p = outline[(i + n - 1) % n], q = outline[i], r = outline[(i + 1) % n];
        float ax = q.x - p.x, ay = q.y - p.y, bx = r.x - q.x, by = r.y - q.y;
        float al = std::max(0.0001f, std::hypot(ax, ay)), bl = std::max(0.0001f, std::hypot(bx, by));
        float nx = ay / al + by / bl, ny = -ax / al - bx / bl, nl = std::max(0.0001f, std::hypot(nx, ny));
        nx /= nl; ny /= nl;
        float miter = 1.f / std::max(0.5f, nx * ay / al - ny * ax / al);
        in[i] = {q.x - nx * inner * miter, q.y - ny * inner * miter};
        out[i] = {q.x + nx * outer * miter, q.y + ny * outer * miter};
    }
    for (size_t i = 0; i < n; ++i) {
        size_t j = (i + 1) % n;
        vertex(v, center, c, a); vertex(v, in[i], c, a); vertex(v, in[j], c, a);
        vertex(v, in[i], c, a); vertex(v, out[i], c, 0.f); vertex(v, out[j], c, 0.f);
        vertex(v, in[i], c, a); vertex(v, out[j], c, 0.f); vertex(v, in[j], c, a);
    }
}

inline void arc(std::vector<Point>& path, float cx, float cy, float radius, float from, float to) {
    int steps = std::max(2, static_cast<int>(std::ceil(radius * 1.5f)));
    for (int i = 0; i <= steps; ++i) { float t = from + (to - from) * i / steps; path.push_back({cx + std::cos(t) * radius, cy + std::sin(t) * radius}); }
}

constexpr float Pi = 3.14159265f;

inline std::vector<Point> roundPath(float x0, float y0, float x1, float y1, float top, float bottom) {
    float limit = std::min(x1 - x0, y1 - y0) * 0.5f;
    top = std::min(top, limit); bottom = std::min(bottom, limit);
    std::vector<Point> path;
    if (top > 0.f) { arc(path, x0 + top, y0 + top, top, Pi, Pi * 1.5f); arc(path, x1 - top, y0 + top, top, Pi * 1.5f, Pi * 2.f); }
    else { path.push_back({x0, y0}); path.push_back({x1, y0}); }
    if (bottom > 0.f) { arc(path, x1 - bottom, y1 - bottom, bottom, 0.f, Pi * 0.5f); arc(path, x0 + bottom, y1 - bottom, bottom, Pi * 0.5f, Pi); }
    else { path.push_back({x1, y1}); path.push_back({x0, y1}); }
    return path;
}

inline void roundRect(std::vector<float>& v, float x0, float y0, float x1, float y1, float top, float bottom, const ThemeColor& c, float a = 1.f) {
    if (x1 <= x0 || y1 <= y0) return;
    fill(v, roundPath(x0, y0, x1, y1, top, bottom), {(x0 + x1) * 0.5f, (y0 + y1) * 0.5f}, c, a);
}
inline void roundRect(std::vector<float>& v, float x0, float y0, float x1, float y1, float radius, const ThemeColor& c, float a = 1.f) { roundRect(v, x0, y0, x1, y1, radius, radius, c, a); }

inline void circle(std::vector<float>& v, float cx, float cy, float radius, const ThemeColor& c, float a = 1.f) { roundRect(v, cx - radius, cy - radius, cx + radius, cy + radius, radius, c, a); }

// A drop shadow: a few feathered copies, each softer than the last, approximate a blur.
inline void shadow(std::vector<float>& v, float x0, float y0, float x1, float y1, float radius, float spread = 14.f, float strength = 0.34f) {
    const ThemeColor black{0.f, 0.f, 0.f, 1.f};
    for (int i = 0; i < 3; ++i) {
        float outer = spread * (i + 1) / 3.f, drop = 1.f + i;
        fill(v, roundPath(x0, y0 + drop, x1, y1 + drop, radius, radius), {(x0 + x1) * 0.5f, (y0 + y1) * 0.5f + drop}, black, strength / 3.f, 0.5f, outer);
    }
}

// The surface of every menu, popup, overlay and dialog.
inline void panel(std::vector<float>& v, float x0, float y0, float x1, float y1, float radius, const ThemeColor& bg, const ThemeColor& edge, bool shadowed = true) {
    if (shadowed) shadow(v, x0, y0, x1, y1, radius, 14.f, UiTheme::instance().isLight() ? 0.16f : 0.34f);
    roundRect(v, x0, y0, x1, y1, radius, edge);
    roundRect(v, x0 + 1.f, y0 + 1.f, x1 - 1.f, y1 - 1.f, std::max(0.f, radius - 1.f), bg);
}

inline void line(std::vector<float>& v, Point a, Point b, float width, const ThemeColor& c, float alpha = 1.f) {
    float dx = b.x - a.x, dy = b.y - a.y, len = std::hypot(dx, dy);
    if (len < 0.001f) return;
    float nx = dy / len * width * 0.5f, ny = -dx / len * width * 0.5f;
    fill(v, {{a.x + nx, a.y + ny}, {b.x + nx, b.y + ny}, {b.x - nx, b.y - ny}, {a.x - nx, a.y - ny}}, {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}, c, alpha, std::min(0.5f, width * 0.45f), 0.5f);
}

enum class Direction { Left, Right, Up, Down };

inline void chevron(std::vector<float>& v, float cx, float cy, float size, Direction d, const ThemeColor& c, float a = 1.f, float width = 1.4f) {
    float h = size * 0.5f;
    Point p, tip, q;
    if (d == Direction::Right) { p = {cx - h, cy - size}; tip = {cx + h, cy}; q = {cx - h, cy + size}; }
    else if (d == Direction::Left) { p = {cx + h, cy - size}; tip = {cx - h, cy}; q = {cx + h, cy + size}; }
    else if (d == Direction::Down) { p = {cx - size, cy - h}; tip = {cx, cy + h}; q = {cx + size, cy - h}; }
    else { p = {cx - size, cy + h}; tip = {cx, cy - h}; q = {cx + size, cy + h}; }
    line(v, p, tip, width, c, a); line(v, tip, q, width, c, a);
}

inline void cross(std::vector<float>& v, float cx, float cy, float half, const ThemeColor& c, float a = 1.f, float width = 1.3f) {
    line(v, {cx - half, cy - half}, {cx + half, cy + half}, width, c, a);
    line(v, {cx + half, cy - half}, {cx - half, cy + half}, width, c, a);
}

inline void frame(std::vector<float>& v, float x0, float y0, float x1, float y1, float width, const ThemeColor& c, float a = 1.f) {
    rect(v, x0, y0, x1, y0 + width, c, a); rect(v, x0, y1 - width, x1, y1, c, a);
    rect(v, x0, y0 + width, x0 + width, y1 - width, c, a); rect(v, x1 - width, y0 + width, x1, y1 - width, c, a);
}

inline void triangle(std::vector<float>& v, Point a, Point b, Point c, const ThemeColor& color, float alpha = 1.f) {
    if ((b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x) < 0.f) std::swap(b, c);
    fill(v, {a, b, c}, {(a.x + b.x + c.x) / 3.f, (a.y + b.y + c.y) / 3.f}, color, alpha);
}

// A file tab: rounded shoulders on top and feet that curve out into the strip below.
inline void tab(std::vector<float>& v, float x0, float y0, float x1, float y1, float radius, const ThemeColor& c, float a = 1.f) {
    roundRect(v, x0, y0, x1, y1, radius, 0.f, c, a);
    const int steps = 10;
    for (int side = 0; side < 2; ++side) {
        float s = side ? 1.f : -1.f, edge = side ? x1 : x0, cx = edge + s * radius, cy = y1 - radius;
        Point corner{edge, y1};
        for (int i = 0; i < steps; ++i) {
            auto at = [&](int k, float r) { float t = Pi * 0.5f * k / steps; return Point{cx - s * std::cos(t) * r, cy + std::sin(t) * r}; };
            Point p = at(i, radius + 0.5f), q = at(i + 1, radius + 0.5f), po = at(i, radius - 0.5f), qo = at(i + 1, radius - 0.5f);
            vertex(v, corner, c, a); vertex(v, p, c, a); vertex(v, q, c, a);
            vertex(v, p, c, a); vertex(v, po, c, 0.f); vertex(v, qo, c, 0.f);
            vertex(v, p, c, a); vertex(v, qo, c, 0.f); vertex(v, q, c, a);
        }
    }
}

}  // namespace Shapes
