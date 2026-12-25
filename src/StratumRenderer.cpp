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

uniform float u_scale;
uniform float u_frameA;
uniform float u_isLight;
uniform vec3  u_hot;
uniform vec3  u_press;
uniform vec3  u_inkRestLin;
uniform vec3  u_inkMainLin;
uniform vec3  u_riskLin;
uniform int   u_maxd;
uniform int   u_splitDir;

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

// Gradient-normalized G2 continuous Stratum squircle (n = 3.6 -> 2.0)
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

// Smooth cast-mineral polynomial union for sculpted obsidian cross fillet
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

    // Concentric 10.6 px Mineral Alphabet inside [0..68, 0..20] logical quad (local center y = 10.0):
    // Close center 12.5, Hide center 33.5, Fill center 53.0
    int idx = (v_log.x < 23.0) ? 0 : ((v_log.x < 43.25) ? 1 : 2);
    float cx = (idx == 0) ? 12.5 : ((idx == 1) ? 33.5 : 53.0);
    vec2 lp = v_log - vec2(cx, 10.0);

    float hot   = (idx == 0) ? u_hot.x   : ((idx == 1) ? u_hot.y   : u_hot.z);
    float press = (idx == 0) ? u_press.x : ((idx == 1) ? u_press.y : u_press.z);
    float wake  = max(hot, press);

    float sc = 1.0 - 0.07 * press;
    vec2  gp = (lp - vec2(0.0, 0.55 * press)) / max(sc, 0.88);

    float dG = 1e4;
    float extraSplitA = 0.0;

    if (idx == 0) {
        float arm = 3.90;
        float rArm = 1.15;
        float d1 = sdSeg(gp, vec2(-arm, -arm), vec2(arm, arm)) - rArm;
        float d2 = sdSeg(gp, vec2(arm, -arm), vec2(-arm, arm)) - rArm;
        dG = smin(d1, d2, 0.42);
    } else if (idx == 1) {
        dG = sdRoundBox(gp, vec2(5.10, 1.05), 1.00);
    } else {
        float dOut   = sdSquircleBox(gp, vec2(5.30, 5.30), 2.70);
        float dIn    = sdSquircleBox(gp, vec2(3.38, 3.38), 1.32);
        float dFrame = max(dOut, -dIn);
        if (u_splitDir != 0) {
            dG = dFrame;
            float halfSide = (u_splitDir < 0) ? (-gp.x - 0.28) : (gp.x - 0.28);
            float dHalf = max(dIn + 0.15, -halfSide);
            extraSplitA = (1.0 - smoothstep(-aa, aa, dHalf)) * 0.55;
        } else if (u_maxd != 0) {
            float dCore = sdSquircleBox(gp, vec2(1.65, 1.65), 0.72);
            dG = min(dFrame, dCore);
        } else {
            dG = dFrame;
        }
    }

    vec3 baseLin = (idx == 0) ? mix(u_inkRestLin, u_riskLin, wake)
                              : mix(u_inkRestLin, u_inkMainLin, wake);
    vec3 colLin = baseLin * (1.0 - 0.12 * press);

    vec3  dstP = vec3(0.0);
    float dstA = 0.0;
    if (extraSplitA > 0.001)
        overPremul(dstP, dstA, baseLin, extraSplitA);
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
    m_uIsLight    = glGetUniformLocation(m_program, "u_isLight");
    m_uHot        = glGetUniformLocation(m_program, "u_hot");
    m_uPress      = glGetUniformLocation(m_program, "u_press");
    m_uInkRestLin = glGetUniformLocation(m_program, "u_inkRestLin");
    m_uInkMainLin = glGetUniformLocation(m_program, "u_inkMainLin");
    m_uRiskLin    = glGetUniformLocation(m_program, "u_riskLin");
    m_uMaxd       = glGetUniformLocation(m_program, "u_maxd");
    m_uSplitDir   = glGetUniformLocation(m_program, "u_splitDir");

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
        // Dark mineral ink on light surfaces
        m_inkRestLin[0] = srgbToLinear(0.26f);
        m_inkRestLin[1] = srgbToLinear(0.26f);
        m_inkRestLin[2] = srgbToLinear(0.28f);
        m_inkMainLin[0] = srgbToLinear(0.10f);
        m_inkMainLin[1] = srgbToLinear(0.10f);
        m_inkMainLin[2] = srgbToLinear(0.11f);
        m_riskLin[0]    = srgbToLinear(0.76f);
        m_riskLin[1]    = srgbToLinear(0.29f);
        m_riskLin[2]    = srgbToLinear(0.26f);
    } else {
        // Light mineral ink on dark surfaces
        m_inkRestLin[0] = srgbToLinear(0.72f);
        m_inkRestLin[1] = srgbToLinear(0.73f);
        m_inkRestLin[2] = srgbToLinear(0.76f);
        m_inkMainLin[0] = srgbToLinear(0.94f);
        m_inkMainLin[1] = srgbToLinear(0.94f);
        m_inkMainLin[2] = srgbToLinear(0.96f);
        m_riskLin[0]    = srgbToLinear(0.88f);
        m_riskLin[1]    = srgbToLinear(0.42f);
        m_riskLin[2]    = srgbToLinear(0.39f);
    }
}

void CStratumControlRenderer::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const CBox& logicalQuad,
                                   float frameAlpha, const SStratumPalette& palette,
                                   const Vector2D& hotWeights, float hotFill,
                                   const Vector2D& pressWeights, float pressFill,
                                   bool isMaximized, int splitDir) {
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

    GLint prevProg = 0;
    GLint prevVao  = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);

    Render::GL::g_pHyprOpenGL->blend(true);
    glUseProgram(m_program);
    glBindVertexArray(m_vao);

    glUniformMatrix3fv(m_uProj, 1, GL_TRUE, proj.data());
    glUniform2f(m_uLogSize, static_cast<float>(logicalQuad.width), static_cast<float>(logicalQuad.height));
    glUniform1f(m_uScale, monitor->m_scale);
    glUniform1f(m_uFrameA, frameAlpha);
    glUniform1f(m_uIsLight, palette.isLight ? 1.f : 0.f);
    glUniform3f(m_uHot, static_cast<float>(hotWeights.x), static_cast<float>(hotWeights.y), hotFill);
    glUniform3f(m_uPress, static_cast<float>(pressWeights.x), static_cast<float>(pressWeights.y), pressFill);
    glUniform3fv(m_uInkRestLin, 1, m_inkRestLin);
    glUniform3fv(m_uInkMainLin, 1, m_inkMainLin);
    glUniform3fv(m_uRiskLin, 1, m_riskLin);
    glUniform1i(m_uMaxd, isMaximized ? 1 : 0);
    glUniform1i(m_uSplitDir, splitDir);

    for (const auto& rect : damage.getRects()) {
        Render::GL::g_pHyprOpenGL->scissor(ctx, &rect, false);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    Render::GL::g_pHyprOpenGL->scissor(ctx, static_cast<const pixman_box32*>(nullptr), true);
    glBindVertexArray(prevVao);
    glUseProgram(prevProg);
}
