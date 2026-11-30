#pragma once
// ============================================================================
// AerosUI OpenGL 3.3 native renderer backend (zero Dear ImGui dependency)
// Uploads aerosui::FontAtlas RGBA8 texture and renders bgDraw / fgDraw lists.
// ============================================================================

#include "aeros_ui.h"
#include <glad/glad.h>
#include <cstddef>

namespace aerosui {

class GL3Renderer {
public:
    GL3Renderer() = default;
    ~GL3Renderer() { shutdown(); }

    GL3Renderer(const GL3Renderer&) = delete;
    GL3Renderer& operator=(const GL3Renderer&) = delete;

    bool init() {
        if (program_) return true;
        static const char* kVS = R"GLSL(
#version 330 core
layout (location = 0) in vec2 aPos;
layout (location = 1) in vec2 aUV;
layout (location = 2) in vec4 aCol;
uniform vec2 uDispSize;
out vec2 vUV;
out vec4 vCol;
void main() {
    vUV = aUV;
    vCol = aCol;
    vec2 ndc = vec2(2.0 * aPos.x / uDispSize.x - 1.0,
                    1.0 - 2.0 * aPos.y / uDispSize.y);
    gl_Position = vec4(ndc, 0.0, 1.0);
}
)GLSL";
        static const char* kFS = R"GLSL(
#version 330 core
in vec2 vUV;
in vec4 vCol;
uniform sampler2D uFontTex;
out vec4 FragColor;
void main() {
    FragColor = vCol * texture(uFontTex, vUV);
}
)GLSL";

        auto compile = [](GLenum type, const char* src) -> GLuint {
            GLuint s = glCreateShader(type);
            glShaderSource(s, 1, &src, nullptr);
            glCompileShader(s);
            GLint ok = 0;
            glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                glDeleteShader(s);
                return 0;
            }
            return s;
        };
        GLuint vs = compile(GL_VERTEX_SHADER, kVS);
        GLuint fs = compile(GL_FRAGMENT_SHADER, kFS);
        if (!vs || !fs) {
            if (vs) glDeleteShader(vs);
            if (fs) glDeleteShader(fs);
            return false;
        }
        program_ = glCreateProgram();
        glAttachShader(program_, vs);
        glAttachShader(program_, fs);
        glLinkProgram(program_);
        glDeleteShader(vs);
        glDeleteShader(fs);
        GLint linked = 0;
        glGetProgramiv(program_, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program_);
            program_ = 0;
            return false;
        }
        uDispLoc_ = glGetUniformLocation(program_, "uDispSize");
        uTexLoc_  = glGetUniformLocation(program_, "uFontTex");

        glGenVertexArrays(1, &vao_);
        glGenBuffers(1, &vbo_);
        glGenBuffers(1, &ebo_);
        glBindVertexArray(vao_);
        glBindBuffer(GL_ARRAY_BUFFER, vbo_);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(DrawVert), (void*)offsetof(DrawVert, x));
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(DrawVert), (void*)offsetof(DrawVert, u));
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(DrawVert), (void*)offsetof(DrawVert, col));
        glBindVertexArray(0);
        return true;
    }

    void uploadAtlas(FontAtlas& atlas) {
        if (atlas.rgbaPixels.empty() || atlas.width <= 0 || atlas.height <= 0) return;
        if (!fontTex_) glGenTextures(1, &fontTex_);
        glBindTexture(GL_TEXTURE_2D, fontTex_);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, atlas.width, atlas.height, 0,
                     GL_RGBA, GL_UNSIGNED_BYTE, atlas.rgbaPixels.data());
        atlas.gpuTexId = static_cast<uint64_t>(fontTex_);
        atlas.dirty = false;
    }

    void render(Context& ctx, int fbWidth, int fbHeight) {
        if (fbWidth <= 0 || fbHeight <= 0) return;
        if (!program_ && !init()) return;
        if (ctx.atlas.dirty || !fontTex_) uploadAtlas(ctx.atlas);

        GLboolean wasBlend = glIsEnabled(GL_BLEND);
        GLboolean wasCull = glIsEnabled(GL_CULL_FACE);
        GLboolean wasDepth = glIsEnabled(GL_DEPTH_TEST);
        GLboolean wasScissor = glIsEnabled(GL_SCISSOR_TEST);

        glEnable(GL_BLEND);
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
        glDisable(GL_CULL_FACE);
        glDisable(GL_DEPTH_TEST);
        glEnable(GL_SCISSOR_TEST);
        glViewport(0, 0, fbWidth, fbHeight);

        glUseProgram(program_);
        const float dispW = ctx.input.displaySize.x > 1.0f ? ctx.input.displaySize.x : static_cast<float>(fbWidth);
        const float dispH = ctx.input.displaySize.y > 1.0f ? ctx.input.displaySize.y : static_cast<float>(fbHeight);
        glUniform2f(uDispLoc_, dispW, dispH);
        glUniform1i(uTexLoc_, 0);
        glActiveTexture(GL_TEXTURE0);
        glBindVertexArray(vao_);

        const float scaleX = static_cast<float>(fbWidth) / dispW;
        const float scaleY = static_cast<float>(fbHeight) / dispH;

        auto drawList = [&](const DrawList& dl) {
            if (dl.vtx.empty() || dl.idx.empty() || dl.cmds.empty()) return;
            glBindBuffer(GL_ARRAY_BUFFER, vbo_);
            glBufferData(GL_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(dl.vtx.size() * sizeof(DrawVert)),
                         dl.vtx.data(), GL_STREAM_DRAW);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo_);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER,
                         static_cast<GLsizeiptr>(dl.idx.size() * sizeof(uint32_t)),
                         dl.idx.data(), GL_STREAM_DRAW);

            for (const DrawCmd& cmd : dl.cmds) {
                if (cmd.elemCount == 0) continue;
                const int sx = static_cast<int>(cmd.clipRect.x * scaleX);
                const int sy = static_cast<int>(fbHeight - (cmd.clipRect.y + cmd.clipRect.h) * scaleY);
                const int sw = static_cast<int>(cmd.clipRect.w * scaleX);
                const int sh = static_cast<int>(cmd.clipRect.h * scaleY);
                if (sw <= 0 || sh <= 0) continue;
                glScissor(sx < 0 ? 0 : sx, sy < 0 ? 0 : sy, sw, sh);
                GLuint tex = cmd.textureId ? static_cast<GLuint>(cmd.textureId) : fontTex_;
                glBindTexture(GL_TEXTURE_2D, tex);
                glDrawElements(GL_TRIANGLES,
                               static_cast<GLsizei>(cmd.elemCount),
                               GL_UNSIGNED_INT,
                               reinterpret_cast<const void*>(static_cast<uintptr_t>(cmd.idxOffset) * sizeof(uint32_t)));
            }
        };

        drawList(ctx.bgDraw);
        drawList(ctx.fgDraw);

        glBindVertexArray(0);
        glUseProgram(0);
        if (!wasBlend) glDisable(GL_BLEND);
        if (wasCull) glEnable(GL_CULL_FACE);
        if (wasDepth) glEnable(GL_DEPTH_TEST);
        if (!wasScissor) glDisable(GL_SCISSOR_TEST);
    }

    void shutdown() {
        if (fontTex_) { glDeleteTextures(1, &fontTex_); fontTex_ = 0; }
        if (vao_) { glDeleteVertexArrays(1, &vao_); vao_ = 0; }
        if (vbo_) { glDeleteBuffers(1, &vbo_); vbo_ = 0; }
        if (ebo_) { glDeleteBuffers(1, &ebo_); ebo_ = 0; }
        if (program_) { glDeleteProgram(program_); program_ = 0; }
    }

private:
    GLuint program_ = 0;
    GLuint vao_ = 0;
    GLuint vbo_ = 0;
    GLuint ebo_ = 0;
    GLuint fontTex_ = 0;
    GLint uDispLoc_ = -1;
    GLint uTexLoc_ = -1;
};

} // namespace aerosui
