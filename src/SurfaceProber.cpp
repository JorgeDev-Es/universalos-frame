#include "SurfaceProber.hpp"

#include <EGL/egl.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/protocols/core/Compositor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Texture.hpp>

namespace {

constexpr const char* kProbeVert = R"(#version 300 es
out vec2 v_t;
void main() {
    vec2 p = vec2((gl_VertexID == 1) ? 3.0 : -1.0, (gl_VertexID == 2) ? 3.0 : -1.0);
    v_t = p * 0.5 + 0.5;
    gl_Position = vec4(p, 0.0, 1.0);
}
)";

constexpr const char* kProbeFrag2D = R"(#version 300 es
precision mediump float;
in vec2 v_t;
uniform sampler2D u_tex;
uniform vec4 u_uv;
uniform float u_forceOpaque;
out vec4 o_col;
void main() {
    float u = mix(u_uv.x, u_uv.z, clamp(v_t.x, 0.0, 1.0));
    vec4 c0 = texture(u_tex, vec2(u, u_uv.y));
    vec4 c1 = texture(u_tex, vec2(u, mix(u_uv.y, u_uv.w, 0.5)));
    vec4 c2 = texture(u_tex, vec2(u, u_uv.w));
    vec4 c  = (c0 + c1 + c2) / 3.0;
    o_col   = vec4(c.rgb, mix(c.a, 1.0, u_forceOpaque));
}
)";

constexpr const char* kProbeFragExt = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision mediump float;
in vec2 v_t;
uniform samplerExternalOES u_tex;
uniform vec4 u_uv;
uniform float u_forceOpaque;
out vec4 o_col;
void main() {
    float u = mix(u_uv.x, u_uv.z, clamp(v_t.x, 0.0, 1.0));
    vec4 c0 = texture(u_tex, vec2(u, u_uv.y));
    vec4 c1 = texture(u_tex, vec2(u, mix(u_uv.y, u_uv.w, 0.5)));
    vec4 c2 = texture(u_tex, vec2(u, u_uv.w));
    vec4 c  = (c0 + c1 + c2) / 3.0;
    o_col   = vec4(c.rgb, mix(c.a, 1.0, u_forceOpaque));
}
)";

GLuint compileProbeShader(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    if (!s)
        return 0;
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint linkProbeProgram(const char* fragSrc) {
    GLuint vs = compileProbeShader(GL_VERTEX_SHADER, kProbeVert);
    GLuint fs = compileProbeShader(GL_FRAGMENT_SHADER, fragSrc);
    if (!vs || !fs) {
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, vs);
    glAttachShader(p, fs);
    glLinkProgram(p);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

} // namespace

CSurfaceProber::~CSurfaceProber() {
    if (eglGetCurrentContext()) {
        if (m_prog2D) glDeleteProgram(m_prog2D);
        if (m_progExt) glDeleteProgram(m_progExt);
        if (m_fbo) glDeleteFramebuffers(1, &m_fbo);
        if (m_tex) glDeleteTextures(1, &m_tex);
        if (m_vao) glDeleteVertexArrays(1, &m_vao);
    }
}

bool CSurfaceProber::ensureInit() {
    if (m_initialized)
        return true;
    if (m_failed || !eglGetCurrentContext())
        return false;

    m_prog2D  = linkProbeProgram(kProbeFrag2D);
    m_progExt = linkProbeProgram(kProbeFragExt);
    if (!m_prog2D) {
        m_failed = true;
        return false;
    }

    m_uTex2D    = glGetUniformLocation(m_prog2D, "u_tex");
    m_uUv2D     = glGetUniformLocation(m_prog2D, "u_uv");
    m_uOpaque2D = glGetUniformLocation(m_prog2D, "u_forceOpaque");

    if (m_progExt) {
        m_uTexExt    = glGetUniformLocation(m_progExt, "u_tex");
        m_uUvExt     = glGetUniformLocation(m_progExt, "u_uv");
        m_uOpaqueExt = glGetUniformLocation(m_progExt, "u_forceOpaque");
    }

    GLint prevFbo = 0, prevTex = 0, prevVao = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);

    glGenFramebuffers(1, &m_fbo);
    glGenTextures(1, &m_tex);
    glBindTexture(GL_TEXTURE_2D, m_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, m_tex, 0);

    glGenVertexArrays(1, &m_vao);

    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glBindTexture(GL_TEXTURE_2D, prevTex);
    glBindVertexArray(prevVao);

    m_initialized = true;
    return true;
}

SSurfaceProbeResult CSurfaceProber::step(PHLWINDOW window) {
    SSurfaceProbeResult out;
    if (!window || !window->wlSurface() || !window->wlSurface()->resource())
        return out;

    auto tex = window->wlSurface()->resource()->m_current.texture;
    if (!tex || !ensureInit())
        return out;

    const bool isExt  = (tex->m_type == Render::TEXTURE_EXTERNAL);
    const GLenum target = isExt ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    const GLuint prog = isExt ? m_progExt : m_prog2D;
    if (!prog)
        return out;

    GLint prevFbo = 0, prevProg = 0, prevVao = 0, prevActiveTex = 0, prevTex = 0, prevViewport[4] = {0};
    const GLboolean wasBlend   = glIsEnabled(GL_BLEND);
    const GLboolean wasScissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(isExt ? GL_TEXTURE_BINDING_EXTERNAL_OES : GL_TEXTURE_BINDING_2D, &prevTex);
    glGetIntegerv(GL_VIEWPORT, prevViewport);

    glBindFramebuffer(GL_FRAMEBUFFER, m_fbo);
    glViewport(0, 0, 16, 1);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);

    glUseProgram(prog);
    glBindVertexArray(m_vao);
    glBindTexture(target, tex->m_texID);

    if (isExt) {
        glUniform1i(m_uTexExt, 0);
        glUniform4f(m_uUvExt, 0.05f, 0.02f, 0.35f, 0.06f);
        glUniform1f(m_uOpaqueExt, 1.f);
    } else {
        glUniform1i(m_uTex2D, 0);
        glUniform4f(m_uUv2D, 0.05f, 0.02f, 0.35f, 0.06f);
        glUniform1f(m_uOpaque2D, 1.f);
    }

    glDrawArrays(GL_TRIANGLES, 0, 3);

    uint8_t pixels[16 * 4] = {0};
    glReadPixels(0, 0, 16, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

    glBindTexture(target, prevTex);
    glActiveTexture(prevActiveTex);
    glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
    glUseProgram(prevProg);
    glBindVertexArray(prevVao);
    if (wasScissor)
        glEnable(GL_SCISSOR_TEST);
    else
        glDisable(GL_SCISSOR_TEST);
    if (wasBlend)
        glEnable(GL_BLEND);
    else
        glDisable(GL_BLEND);

    double sumR = 0.0, sumG = 0.0, sumB = 0.0;
    for (int i = 0; i < 16; ++i) {
        sumR += pixels[i * 4 + 0] / 255.0;
        sumG += pixels[i * 4 + 1] / 255.0;
        sumB += pixels[i * 4 + 2] / 255.0;
    }
    out.r         = static_cast<float>(sumR / 16.0);
    out.g         = static_cast<float>(sumG / 16.0);
    out.b         = static_cast<float>(sumB / 16.0);
    out.luminance = 0.2126f * out.r + 0.7152f * out.g + 0.0722f * out.b;
    out.isLight   = (out.luminance > 0.52f);
    out.valid     = true;
    return out;
}
