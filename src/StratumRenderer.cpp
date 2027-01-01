#include "StratumRenderer.hpp"

#include <EGL/egl.h>
#include <algorithm>
#include <cmath>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>

namespace {

constexpr const char* kVert = R"(#version 320 es
uniform mat3 u_proj;
uniform vec2 u_logSize;
out vec2 v_log;
void main() {
    vec2 pos = vec2(float(gl_VertexID >> 1), float(gl_VertexID & 1));
    v_log = pos * u_logSize;
    gl_Position = vec4(u_proj * vec3(pos, 1.0), 1.0);
}
)";

constexpr const char* kFrag = R"(#version 320 es
precision highp float;
in vec2 v_log;

uniform vec2  u_logSize;
uniform float u_scale;
uniform float u_frameA;
uniform float u_glyphScale;
uniform float u_isLight;
uniform vec3  u_hot;        // x: Minimize, y: Maximize, z: Close
uniform vec3  u_press;      // x: Minimize, y: Maximize, z: Close
uniform vec3  u_inkRestLin;
uniform vec3  u_inkMainLin;
uniform vec3  u_riskLin;
uniform int   u_maxd;
uniform int   u_isHidden;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;

vec3 linearToSrgb(vec3 c) {
    c = clamp(c, 0.0, 1.0);
    return mix(c * 12.92, 1.055 * pow(max(c, vec3(0.0)), vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), c));
}

float ign(vec2 fc) {
    return fract(52.9829189 * fract(dot(fc, vec2(0.06711056, 0.00583715))));
}
float tpdfDither(vec2 fc) {
    return (ign(fc) + ign(fc + vec2(17.0, 31.0)) - 1.0) / 255.0;
}

// Gradient-normalized G2 continuous Stratum squircle
float sdSquircleBox(vec2 p, vec2 b, float r) {
    float minHalf = min(b.x, b.y);
    float rc = clamp(r, 0.0, minHalf);
    float n = mix(3.6, 2.0, smoothstep(0.65, 1.0, rc / max(minHalf, 0.001)));
    float k = (1.0 - pow(2.0, -0.5)) / max(1.0 - pow(2.0, -1.0 / n), 1e-4);
    float rEff = min(k * rc, minHalf);
    vec2 q = abs(p) - (b - vec2(rEff));
    vec2 m = max(q, vec2(0.0));
    float mMax = max(m.x, m.y);
    if (mMax > 1e-4) {
        vec2 u = m / mMax;
        float s = mMax * pow(pow(u.x, n) + pow(u.y, n), 1.0 / n);
        vec2 g = pow(u, vec2(n - 1.0)) * pow(s / mMax, 1.0 - n);
        return (s - rEff) / max(length(g), 1e-4);
    }
    return max(q.x, q.y) - rEff;
}

float sdRoundBox(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - (b - vec2(r));
    return length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;
}

float sdSeg(vec2 p, vec2 a, vec2 b) {
    vec2 pa = p - a, ba = b - a;
    float h = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-6), 0.0, 1.0);
    return length(pa - ba * h);
}

float smin(float a, float b, float k) {
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

void overPremul(inout vec3 dstP, inout float dstA, vec3 srcLin, float srcA) {
    srcA = clamp(srcA, 0.0, 1.0);
    dstP = srcLin * srcA + dstP * (1.0 - srcA);
    dstA = srcA + dstA * (1.0 - srcA);
}

void main() {
    float aa = 0.58 / max(u_scale, 1.0);

    // Three equal slots left -> right: Minimize (0), Maximize (1), Close (2)
    float slotW = max(u_logSize.x / 3.0, 1.0);
    int   idx   = (v_log.x < slotW) ? 0 : ((v_log.x < slotW * 2.0) ? 1 : 2);
    float cx    = (float(idx) + 0.5) * slotW;
    float cy    = u_logSize.y * 0.5;
    vec2  lp    = v_log - vec2(cx, cy);

    float hot   = (idx == 0) ? u_hot.x   : ((idx == 1) ? u_hot.y   : u_hot.z);
    float press = (idx == 0) ? u_press.x : ((idx == 1) ? u_press.y : u_press.z);
    float wake  = clamp(max(hot, press), 0.0, 1.0);

    // Subtle Liquid Glass hover / press capsule inside the expanded frame
    vec3  dstP = vec3(0.0);
    float dstA = 0.0;
    if (wake > 0.005) {
        vec2  pillHalf = vec2(max(slotW * 0.44, 10.0), max(u_logSize.y * 0.44, 9.0));
        float dPill    = sdRoundBox(lp, pillHalf, min(pillHalf.x, pillHalf.y));
        float pMask    = 1.0 - smoothstep(-aa, aa, dPill);
        if (pMask > 0.001) {
            vec3 fillLin = (idx == 2) ? u_riskLin
                                      : (u_isLight > 0.5 ? vec3(0.08) : vec3(0.95));
            float baseFill = (idx == 2) ? (0.18 + 0.14 * press) : (u_isLight > 0.5 ? (0.09 + 0.08 * press) : (0.13 + 0.09 * press));
            overPremul(dstP, dstA, fillLin, pMask * wake * baseFill);

            // Crisp micro specular rim on active capsule
            float rimMask = (1.0 - smoothstep(0.0, 1.05, abs(dPill + 0.6))) * pMask;
            vec3  rimLin  = (idx == 2) ? mix(u_riskLin, vec3(1.0), 0.35) : vec3(1.0);
            overPremul(dstP, dstA, rimLin, rimMask * wake * 0.24);
        }
    }

    // Glyph geometry (scaled smoothly as the glass expands)
    float sc = max(u_glyphScale, 0.25) * (1.0 - 0.08 * press);
    vec2  gp = (lp - vec2(0.0, 0.55 * press)) / sc;

    float dG = 1e4;
    if (idx == 0) {
        if (u_isHidden != 0) {
            // Restore from hidden: upward arrow matching the Mineral Alphabet stroke weight
            float d1    = sdSeg(gp, vec2(-3.5, 0.2), vec2(0.0, -3.3)) - 0.95;
            float d2    = sdSeg(gp, vec2(0.0, -3.3), vec2(3.5, 0.2)) - 0.95;
            float dStem = sdSeg(gp, vec2(0.0, -2.9), vec2(0.0, 3.8)) - 0.95;
            dG = smin(smin(d1, d2, 0.25), dStem, 0.25);
        } else {
            // Minimize / hide: rounded horizontal dash
            dG = sdRoundBox(gp, vec2(4.90, 1.05), 1.00);
        }
    } else if (idx == 1) {
        // Maximize / restore: G2 squircle frame (+ core when maximized)
        float dOut   = sdSquircleBox(gp, vec2(5.15, 5.15), 2.55);
        float dIn    = sdSquircleBox(gp, vec2(3.25, 3.25), 1.28);
        float dFrame = max(dOut, -dIn);
        if (u_maxd != 0) {
            float dCore = sdSquircleBox(gp, vec2(1.62, 1.62), 0.70);
            dG = min(dFrame, dCore);
        } else {
            dG = dFrame;
        }
    } else {
        // Close: smooth cast-mineral cross
        float arm  = 3.85;
        float rArm = 1.12;
        float d1   = sdSeg(gp, vec2(-arm, -arm), vec2(arm, arm)) - rArm;
        float d2   = sdSeg(gp, vec2(arm, -arm), vec2(-arm, arm)) - rArm;
        dG = smin(d1, d2, 0.42);
    }

    vec3 baseLin = (idx == 2) ? mix(u_inkRestLin, u_riskLin, wake)
                              : mix(u_inkRestLin, u_inkMainLin, wake);
    vec3 colLin  = baseLin * (1.0 - 0.10 * press);

    float gMask = 1.0 - smoothstep(-aa, aa, dG);
    if (gMask > 0.001)
        overPremul(dstP, dstA, colLin, gMask);

    if (dstA < 0.0005)
        discard;

    vec3  unpremul = clamp(dstP / max(dstA, 1e-5), 0.0, 1.0);
    vec3  srgb     = clamp(linearToSrgb(unpremul) + vec3(tpdfDither(gl_FragCoord.xy)), 0.0, 1.0);
    float outA     = dstA * u_frameA;
    if (outA < 0.0005)
        discard;
    vec4 outC   = vec4(srgb * outA, outA);
    fragColor   = outC;
    mirrorColor = outC;
}
)";

float srgbToLinear(float c) {
    c = std::clamp(c, 0.f, 1.f);
    return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

GLuint compileShader(GLenum type, const char* src) {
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

} // namespace

CStratumControlRenderer::~CStratumControlRenderer() {
    if (eglGetCurrentContext()) {
        if (m_program)
            glDeleteProgram(m_program);
        if (m_vao)
            glDeleteVertexArrays(1, &m_vao);
    }
}

bool CStratumControlRenderer::ensureInit() {
    if (m_initialized)
        return true;
    if (m_failed || !eglGetCurrentContext())
        return false;

    GLuint vs = compileShader(GL_VERTEX_SHADER, kVert);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFrag);
    if (!vs || !fs) {
        m_diag = std::format("shader compile fail vs={} fs={}", vs, fs);
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        m_failed = true;
        return false;
    }

    m_program = glCreateProgram();
    glAttachShader(m_program, vs);
    glAttachShader(m_program, fs);
    glLinkProgram(m_program);
    glDeleteShader(vs);
    glDeleteShader(fs);

    GLint linked = 0;
    glGetProgramiv(m_program, GL_LINK_STATUS, &linked);
    if (!linked) {
        m_diag = "link fail";
        glDeleteProgram(m_program);
        m_program = 0;
        m_failed  = true;
        return false;
    }

    m_uProj       = glGetUniformLocation(m_program, "u_proj");
    m_uLogSize    = glGetUniformLocation(m_program, "u_logSize");
    m_uScale      = glGetUniformLocation(m_program, "u_scale");
    m_uFrameA     = glGetUniformLocation(m_program, "u_frameA");
    m_uGlyphScale = glGetUniformLocation(m_program, "u_glyphScale");
    m_uIsLight    = glGetUniformLocation(m_program, "u_isLight");
    m_uHot        = glGetUniformLocation(m_program, "u_hot");
    m_uPress      = glGetUniformLocation(m_program, "u_press");
    m_uInkRestLin = glGetUniformLocation(m_program, "u_inkRestLin");
    m_uInkMainLin = glGetUniformLocation(m_program, "u_inkMainLin");
    m_uRiskLin    = glGetUniformLocation(m_program, "u_riskLin");
    m_uMaxd       = glGetUniformLocation(m_program, "u_maxd");
    m_uIsHidden   = glGetUniformLocation(m_program, "u_isHidden");

    GLint prevVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGenVertexArrays(1, &m_vao);
    glBindVertexArray(prevVao);

    m_initialized = true;
    m_diag        = "ok";
    return true;
}

void CStratumControlRenderer::resolveColors(const SStratumPalette& palette) {
    if (palette.hasCustom) {
        m_inkRestLin[0] = srgbToLinear(palette.customRest.r);
        m_inkRestLin[1] = srgbToLinear(palette.customRest.g);
        m_inkRestLin[2] = srgbToLinear(palette.customRest.b);
        m_inkMainLin[0] = srgbToLinear(palette.customMain.r);
        m_inkMainLin[1] = srgbToLinear(palette.customMain.g);
        m_inkMainLin[2] = srgbToLinear(palette.customMain.b);
        m_riskLin[0]    = srgbToLinear(palette.customRisk.r);
        m_riskLin[1]    = srgbToLinear(palette.customRisk.g);
        m_riskLin[2]    = srgbToLinear(palette.customRisk.b);
        return;
    }

    if (palette.isLight) {
        m_inkRestLin[0] = srgbToLinear(0.24f);
        m_inkRestLin[1] = srgbToLinear(0.24f);
        m_inkRestLin[2] = srgbToLinear(0.27f);
        m_inkMainLin[0] = srgbToLinear(0.08f);
        m_inkMainLin[1] = srgbToLinear(0.08f);
        m_inkMainLin[2] = srgbToLinear(0.10f);
        m_riskLin[0]    = srgbToLinear(0.78f);
        m_riskLin[1]    = srgbToLinear(0.24f);
        m_riskLin[2]    = srgbToLinear(0.22f);
    } else {
        m_inkRestLin[0] = srgbToLinear(0.76f);
        m_inkRestLin[1] = srgbToLinear(0.77f);
        m_inkRestLin[2] = srgbToLinear(0.80f);
        m_inkMainLin[0] = srgbToLinear(0.96f);
        m_inkMainLin[1] = srgbToLinear(0.96f);
        m_inkMainLin[2] = srgbToLinear(0.98f);
        m_riskLin[0]    = srgbToLinear(0.94f);
        m_riskLin[1]    = srgbToLinear(0.38f);
        m_riskLin[2]    = srgbToLinear(0.36f);
    }
}

void CStratumControlRenderer::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const CBox& logicalQuad,
                                   float frameAlpha, float glyphScale, const SStratumPalette& palette,
                                   float hotMin, float hotMax, float hotClose,
                                   float pressMin, float pressMax, float pressClose,
                                   bool isMaximized, bool isHiddenWs) {
    if (!monitor || !Render::GL::g_pHyprOpenGL || !g_pHyprRenderer || frameAlpha <= 0.001f)
        return;

    if (!ensureInit())
        return;

    CBox box = logicalQuad;
    box.translate(-monitor->m_position);
    box.scale(monitor->m_scale);
    box.round();
    ctx.m_data.renderModif.applyToBox(box);

    if (box.width < 1.0 || box.height < 1.0)
        return;

    CRegion damage = ctx.m_data.damage;
    damage.intersect(CRegion{box});
    if (damage.empty()) {
        m_diag = "damage_empty";
        return;
    }
    m_diag = std::format("drawn rects={} box=({:.0f},{:.0f},{:.0f}x{:.0f})",
                         damage.getRects().size(), box.x, box.y, box.width, box.height);

    resolveColors(palette);

    const Mat3x3 projMat = g_pHyprRenderer->projectBoxToTarget(ctx, box, HYPRUTILS_TRANSFORM_NORMAL);
    const auto   proj    = projMat.getMatrix();

    GLint prevProg = 0, prevVao = 0;
    GLint prevSrcRgb = 0, prevDstRgb = 0, prevSrcA = 0, prevDstA = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);

    Render::GL::g_pHyprOpenGL->blend(true);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(m_program);
    glBindVertexArray(m_vao);

    glUniformMatrix3fv(m_uProj, 1, GL_TRUE, proj.data());
    glUniform2f(m_uLogSize, static_cast<float>(logicalQuad.width), static_cast<float>(logicalQuad.height));
    glUniform1f(m_uScale, monitor->m_scale);
    glUniform1f(m_uFrameA, frameAlpha);
    glUniform1f(m_uGlyphScale, glyphScale);
    glUniform1f(m_uIsLight, palette.isLight ? 1.f : 0.f);
    glUniform3f(m_uHot, hotMin, hotMax, hotClose);
    glUniform3f(m_uPress, pressMin, pressMax, pressClose);
    glUniform3fv(m_uInkRestLin, 1, m_inkRestLin);
    glUniform3fv(m_uInkMainLin, 1, m_inkMainLin);
    glUniform3fv(m_uRiskLin, 1, m_riskLin);
    glUniform1i(m_uMaxd, isMaximized ? 1 : 0);
    glUniform1i(m_uIsHidden, isHiddenWs ? 1 : 0);

    for (const auto& rect : damage.getRects()) {
        Render::GL::g_pHyprOpenGL->scissor(ctx, &rect, false);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    Render::GL::g_pHyprOpenGL->scissor(ctx, static_cast<const pixman_box32*>(nullptr), true);
    glBlendFuncSeparate(prevSrcRgb, prevDstRgb, prevSrcA, prevDstA);
    glBindVertexArray(prevVao);
    glUseProgram(prevProg);
}
