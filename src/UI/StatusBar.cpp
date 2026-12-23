#include "Theme/UiTheme.h"
#include "UI/StatusBar.h"
#include "UI/Shapes.h"
#include "Renderer/FontAtlas.h"
#include "Renderer/GLRenderer.h"
#include <GL/glew.h>
#include <cstdio>

extern GLuint gl_vao();
extern GLuint gl_vbo();

static void addStatusRect(std::vector<float>& verts, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
    verts.insert(verts.end(), { x0,y0, 0,0, r,g,b,a, x0,y1, 0,0, r,g,b,a, x1,y1, 0,0, r,g,b,a });
    verts.insert(verts.end(), { x0,y0, 0,0, r,g,b,a, x1,y1, 0,0, r,g,b,a, x1,y0, 0,0, r,g,b,a });
}

void StatusBar::appendSolidRects(FontAtlas& font, std::vector<float>& verts, float windowW, float windowH,
                                 size_t line, size_t col, const std::string& branch) {
    if (!visible_) return;
    float barY = windowH - height_;
    addStatusRect(verts, 0, barY, windowW, windowH, UiTheme::instance().statusBar.r, UiTheme::instance().statusBar.g, UiTheme::instance().statusBar.b, 1.f);

    if (!branch.empty()) {
        char buf[64];
        snprintf(buf, sizeof(buf), "Line %zu, Col %zu", line + 1, col + 1);
        const ThemeColor c = UiTheme::instance().dim();
        const float ix = 12.f + font.measureText(buf) + 24.f, cy = std::floor(barY + height_ * 0.5f) + 0.5f;
        Shapes::line(verts, {ix + 2.f, cy - 2.5f}, {ix + 2.f, cy + 2.5f}, 1.2f, c);
        Shapes::line(verts, {ix + 8.f, cy - 1.f}, {ix + 2.5f, cy + 2.f}, 1.2f, c);
        Shapes::circle(verts, ix + 2.f, cy - 4.f, 1.9f, c); Shapes::circle(verts, ix + 2.f, cy + 4.f, 1.9f, c); Shapes::circle(verts, ix + 8.f, cy - 2.5f, 1.9f, c);
    }
}

void StatusBar::drawText(FontAtlas& font, float windowW, float windowH,
                         size_t line, size_t col, const std::string& syntaxName, bool useTabs, int tabSize, const std::string& branch) {
    UiTheme::ChromeScope chromeScope;
    if (!visible_) return;
    const float textY = windowH - height_ + (height_ - font.lineHeight()) * 0.5f;
    char buf[64];
    snprintf(buf, sizeof(buf), "Line %zu, Col %zu", line + 1, col + 1);
    font.drawText(buf, 12.f, textY, 0.72f, 0.73f, 0.75f, 1.f);

    if (!branch.empty()) {
        float branchX = 12.f + font.measureText(buf) + 24.f;
        font.drawText(branch, branchX + 16.f, textY, 0.72f, 0.73f, 0.75f, 1.f);
    }

    char indentBuf[64];
    snprintf(indentBuf, sizeof(indentBuf), useTabs ? "Tab Size: %d" : "Spaces: %d", tabSize);
    float synW = font.measureText(syntaxName);
    float indW = font.measureText(indentBuf);
    float rightEdge = windowW - 12.f;
    syntaxLabelX_ = rightEdge - synW;
    syntaxLabelW_ = synW + 6.f;
    indentLabelX_ = syntaxLabelX_ - indW - 24.f;
    indentLabelW_ = indW + 6.f;
    font.drawText(indentBuf, indentLabelX_ + 3.f, textY, 0.72f, 0.73f, 0.75f, 1.f);
    font.drawText(syntaxName, syntaxLabelX_ + 3.f, textY, 0.72f, 0.73f, 0.75f, 1.f);
}

void StatusBar::draw(FontAtlas& font, float windowW, float windowH, float,
                     size_t line, size_t col, const std::string& syntaxName, bool useTabs, int tabSize, const std::string& branch) {
    if (!visible_) return;
    std::vector<float> verts;
    appendSolidRects(font, verts, windowW, windowH, line, col, branch);
    if (!verts.empty()) {
        GLRenderer::setDrawMode(2);
        glBindVertexArray(gl_vao());
        glBindBuffer(GL_ARRAY_BUFFER, gl_vbo());
        glBufferData(GL_ARRAY_BUFFER, verts.size() * sizeof(float), verts.data(), GL_DYNAMIC_DRAW);
        glBindTexture(GL_TEXTURE_2D, 0);
        glDrawArrays(GL_TRIANGLES, 0, (GLsizei)(verts.size() / 8));
        glBindVertexArray(0);
        GLRenderer::setDrawMode(0);
    }
    drawText(font, windowW, windowH, line, col, syntaxName, useTabs, tabSize, branch);
}
