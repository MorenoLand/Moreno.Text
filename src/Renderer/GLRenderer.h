#pragma once
#include <SDL2/SDL.h>
#include <GL/glew.h>
#include <string>
#include <vector>

namespace GLRenderer {
    bool init(int logicalWidth, int logicalHeight, int drawableWidth, int drawableHeight);
    void destroy();
    void resize(int logicalWidth, int logicalHeight, int drawableWidth, int drawableHeight);
    void beginFrame();
    void endFrame();
    void setDrawMode(int mode); // 0=font atlas, 1=rgba texture, 2=solid
    void drawSolid(std::vector<float>& verts);   // draws and clears a batch of x, y, u, v, r, g, b, a triangles
    void scissor(float x, float y, float width, float height);
}
