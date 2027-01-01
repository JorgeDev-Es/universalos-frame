#include "LiquidGlassRenderer.hpp"

#include <EGL/egl.h>
#include <algorithm>
#include <cmath>

#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>

namespace {

constexpr const char* kVertSrc = R"(#version 320 es
uniform mat3 u_proj;
uniform vec4 u_sizeAndUnit;
out vec2 v_px;
void main() {
    vec2 pos = vec2(float(gl_VertexID >> 1), float(gl_VertexID & 1));
    v_px = pos * u_sizeAndUnit.xy;
    vec3 clip = u_proj * vec3(pos, 1.0);
    gl_Position = vec4(clip.xy, 0.0, 1.0);
}
)";

// Real-time GLES 3.2 Liquid Glass fragment shader matched to universalos-liquid-glass
// (live mipmapped framebuffer refraction, chromatic lip dispersion, Vogel-spiral frost,
// 3D bevel height normals, Fresnel rim, live scene bounce, warm caustic & soft shadow).
constexpr const char* kFragSrc = R"(#version 320 es
precision highp float;

in vec2 v_px;

uniform mat3      u_proj;
uniform sampler2D u_back;
uniform vec4      u_sizeAndUnit;    // xy: padded quad logical px, z: uUnit, w: uDevicePx
uniform vec4      u_centerAndHalf;  // xy: center (design units), zw: half (design units)
uniform vec4      u_shapeParams;    // x: radius, y: bevel, z: cssPx, w: unused
uniform vec4      u_optics1;        // x: textured, y: refract, z: magnify, w: dispersion
uniform vec4      u_optics2;        // x: blurCenter, y: blurEdge, z: blurShift, w: saturation
uniform vec4      u_frostParams;    // x: frost, y: frostBlur, z: frostMix, w: frostEdge
uniform vec4      u_bendParams;     // x: bendCurve, y: edgeBand, z: backSkip, w: unused
uniform vec4      u_light1;         // x: rim, y: caustic, z: inner, w: topRefl
uniform vec4      u_light2;         // x: topBase, y: rimWidth, z: fresnel, w: lightMix
uniform vec2      u_lightDir;
uniform vec4      u_shadowParams;   // x: shadow, y: shadowSoft, z: shadowOffset, w: unused
uniform vec3      u_surface;
uniform vec3      u_color;
uniform vec4      u_border;         // rgb, w: width (design units)
uniform vec4      u_outline;        // rgb, w: alpha
uniform vec2      u_borderAndOut;   // x: borderAlpha, y: outlineWidth (design units)
uniform vec4      u_glow;           // xy: center, z: radius, w: amount
uniform float     u_opacity;
uniform float     u_dpr;

layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 mirrorColor;

vec2 toUv(vec2 d) {
    vec2 qLog  = (d + u_centerAndHalf.xy) * u_sizeAndUnit.z;
    vec2 pos01 = qLog / max(u_sizeAndUnit.xy, vec2(1.0));
    vec2 ndc   = (u_proj * vec3(pos01, 1.0)).xy;
    return clamp(ndc * 0.5 + 0.5, vec2(0.0005), vec2(0.9995));
}

vec3 backdrop(vec2 st, float lod) {
    vec4 c = textureLod(u_back, st, max(lod - u_bendParams.z, 0.0));
    return c.rgb + (1.0 - c.a) * u_surface;
}

vec3 frosted(vec2 p, float sigma) {
    float unitPx = u_sizeAndUnit.z * max(u_dpr, 1.0);
    if (sigma * unitPx < 0.35)
        return backdrop(toUv(p), max(u_optics2.z, 0.0));
    float lod   = max(log2(max(sigma * 0.78 * unitPx, 1.0)) - 0.5, 0.0);
    float inv2s = 0.5 / max(sigma * sigma, 1e-4);
    vec3  sum   = vec3(0.0);
    float total = 0.0;
    for (int i = 0; i < 32; i++) {
        float f = float(i) + 0.5;
        float r = sqrt(f / 32.0) * 2.5 * sigma;
        float a = f * 2.39996323;
        float w = exp(-r * r * inv2s);
        sum   += backdrop(toUv(p + r * vec2(cos(a), sin(a))), lod) * w;
        total += w;
    }
    return sum / max(total, 1e-4);
}

vec3 bent(vec2 p, vec2 bend, float split, float lod) {
    return vec3(
        backdrop(toUv(p + bend * (1.0 + split)), lod).r,
        backdrop(toUv(p + bend), lod).g,
        backdrop(toUv(p + bend * (1.0 - split)), lod).b
    );
}

float roundRect(vec2 p, vec2 b, float r) {
    vec2 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float dim(float k) { return pow(clamp(k, 0.0, 1.0), 1.0 / 2.2); }
vec3 dim3(vec3 k) { return pow(clamp(k, 0.0, 1.0), vec3(1.0 / 2.2)); }

float height(vec2 p, vec2 halfSize, float radius, float bevel) {
    float t = pow(clamp(-roundRect(p, halfSize, radius) / max(bevel, 1e-3), 0.0, 1.0), 1.0 / 1.4);
    return sqrt(max(0.0, 1.0 - (1.0 - t) * (1.0 - t)));
}

void main() {
    vec2  uSize     = u_sizeAndUnit.xy;
    float uUnit     = max(u_sizeAndUnit.z, 1e-4);
    float uDevicePx = u_sizeAndUnit.w;
    vec2  uCenter   = u_centerAndHalf.xy;
    vec2  uHalf     = max(u_centerAndHalf.zw, vec2(0.5));
    float uRadius   = clamp(u_shapeParams.x, 0.0, min(uHalf.x, uHalf.y));
    float uBevel    = max(u_shapeParams.y, 1.25);

    vec2  local = v_px / uUnit - uCenter;
    float dist  = roundRect(local, uHalf, uRadius);

    float ny = local.y / uHalf.y;
    float nx = local.x / uHalf.x;
    float ly = local.y;

    // Monotonic soft drop shadow
    vec4 outsideCol = vec4(0.0);
    if (u_shadowParams.x > 0.001) {
        float shadowSoft   = max(u_shadowParams.y, 1.0);
        float shadowOffset = u_shadowParams.z;
        float nearSh = 1.0 - smoothstep(0.0, shadowSoft, max(roundRect(local - vec2(0.0, shadowOffset * 0.55), uHalf, uRadius), 0.0));
        float farSh  = 1.0 - smoothstep(0.0, shadowSoft * 1.45, max(roundRect(local - vec2(0.0, shadowOffset), uHalf, uRadius), 0.0));
        float border = min(min(v_px.x, v_px.y), min(uSize.x - v_px.x, uSize.y - v_px.y));
        float sh     = clamp((nearSh * 0.65 + farSh * 0.35) * u_shadowParams.x, 0.0, 0.60)
                     * smoothstep(0.0, max(min(uSize.x, uSize.y) * 0.14, 4.0), border);
        outsideCol = vec4(0.0, 0.0, 0.0, 1.0 - dim(1.0 - sh));
    }

    float aa   = max(fwidth(dist), 0.72 * uDevicePx);
    float mask = 1.0 - smoothstep(-aa, aa, dist);
    if (mask <= 0.0) {
        vec4 outC = outsideCol * u_opacity;
        if (outC.a < 0.0005)
            discard;
        fragColor   = outC;
        mirrorColor = outC;
        return;
    }

    float e       = min(1.0, max(uBevel * 0.18, 0.35));
    float h       = height(local, uHalf, uRadius, uBevel);
    vec2  grad    = vec2(
        height(local + vec2(e, 0.0), uHalf, uRadius, uBevel) - height(local - vec2(e, 0.0), uHalf, uRadius, uBevel),
        height(local + vec2(0.0, e), uHalf, uRadius, uBevel) - height(local - vec2(0.0, e), uHalf, uRadius, uBevel)
    ) / (2.0 * e);
    vec3  normal  = normalize(vec3(-grad * 4.5, 1.0));
    float depth   = clamp(1.0 - h, 0.0, 1.0);
    float edge    = 1.0 - smoothstep(0.0, max(uBevel * u_bendParams.y, 0.8), -dist);
    vec2  rawGrad = vec2(
        roundRect(local + vec2(e, 0.0), uHalf, uRadius) - roundRect(local - vec2(e, 0.0), uHalf, uRadius),
        roundRect(local + vec2(0.0, e), uHalf, uRadius) - roundRect(local - vec2(0.0, e), uHalf, uRadius)
    );
    float gradLen = length(rawGrad);
    vec2  dir     = gradLen > 1e-5 ? rawGrad / gradLen : vec2(0.0, -1.0);

    float uTextured   = u_optics1.x;
    float refractAmt  = u_optics1.y;
    float uMag        = u_optics1.z;
    float uDisp       = u_optics1.w;
    float uBlurCenter = u_optics2.x;
    float uBlurEdge   = u_optics2.y;
    float uBlurShift  = u_optics2.z;
    float uSaturation = u_optics2.w;
    float uFrost      = u_frostParams.x;
    float uFrostBlur  = u_frostParams.y;
    float uFrostMix   = u_frostParams.z;
    float uFrostEdge  = u_frostParams.w;
    float uBendCurve  = max(u_bendParams.x, 0.05);

    vec3 glass;
    if (uTextured > 0.5) {
        vec2  magnified = local / (uMag * h + 1.0);
        float edgeCurve = pow(clamp(edge, 0.0, 1.0), uBendCurve);
        vec2  bend      = -dir * refractAmt * edgeCurve;
        float split     = uDisp * 0.35;
        float lod       = max(mix(uBlurCenter, uBlurEdge, pow(clamp(edge, 0.0, 1.0), 1.3)) + uBlurShift, 0.0);
        vec3  clearCol  = bent(magnified, bend, split, lod);
        if (uFrostBlur > 0.01 && uFrostMix > 0.001) {
            float sigma      = uFrostBlur * mix(1.0, uFrostEdge, pow(clamp(edge, 0.0, 1.0), 1.3));
            vec3  frostCol   = frosted(magnified + bend, sigma);
            float clearLip   = (1.0 - clamp(uFrostEdge, 0.0, 1.0)) * edgeCurve * 0.52;
            float effFrostMx = clamp(uFrostMix * (1.0 - clearLip), 0.0, 1.0);
            glass = mix(clearCol, frostCol, effFrostMx);
        } else {
            glass = clearCol;
        }
        if (uSaturation != 1.0) {
            float lum = dot(glass, vec3(0.2126, 0.7152, 0.0722));
            glass = max(mix(vec3(lum), glass, uSaturation), 0.0);
        }
    } else {
        glass = mix(u_surface, u_color, 1.0 - edge * 0.25);
    }

    // Top studio dome highlight (softly illuminates the curved upper lip)
    float topDome = (1.0 - smoothstep(-0.35, 0.55, ny)) * (1.0 - nx * 0.10);
    glass = mix(glass, vec3(1.0), clamp(topDome * u_light1.w * 0.36 + u_light2.x * 0.22, 0.0, 0.48));

    // Resting frost tint
    glass = mix(glass, u_color, uFrost * step(0.5, uTextured));

    // 3-band inner bevel AO for physical glass thickness
    float up    = clamp(-dir.y, 0.0, 1.0);
    float right = clamp(dir.x, 0.0, 1.0);
    float left  = clamp(-dir.x, 0.0, 1.0);
    float down  = clamp(dir.y, 0.0, 1.0);
    float inner = u_light1.z;
    float innerBand = smoothstep(uBevel * -0.22, uBevel * -0.02, dist);
    glass *= dim3(vec3(1.0 - innerBand * (up * 0.5 + left * 0.55 + right * 0.30 + down * 0.20) * inner * 1.4));
    float deepBand = smoothstep(uBevel * -0.72, uBevel * -0.14, dist);
    glass *= dim3(vec3(1.0 - deepBand * left * inner * 1.1));
    float hx   = (dist + uBevel * 0.45) / max(uBevel * 0.26, 1e-3);
    float ring = exp(-hx * hx);
    glass *= dim3(vec3(1.0 - ring * (right * 0.8 + up * 0.45 + left * 0.35 + down * 0.25) * inner * 1.1));

    // 3D Fresnel + directional specular rim + live backdrop color bounce
    float fresnel  = pow(clamp(1.0 - normal.z, 0.0, 1.0), 4.0);
    float rimW     = max(uDevicePx * 1.05, 0.85) * u_light2.y;
    float rimLine  = 1.0 - smoothstep(0.0, rimW * 1.55, abs(dist + rimW * 1.05));
    float fall     = exp(-(ly / max(uHalf.y * 1.2, 8.0)) * (ly / max(uHalf.y * 1.2, 8.0)));
    float studio   = max(up * up * 0.85 + right * right * fall * 0.75 + left * left * 0.52 + down * down * 0.28, 0.18);
    float lightCos = dot(dir, u_lightDir);
    float facing   = clamp(lightCos, 0.0, 1.0);
    float away     = clamp(-lightCos, 0.0, 1.0);
    float aimed    = max(facing * facing * 0.92 + away * away * 0.52, 0.16);
    float lean     = u_light2.w * 0.42;
    float rimDir   = mix(studio, aimed, lean);
    float front    = mix(max(up, right), facing, lean);
    float back     = mix(left, away, lean);

    vec2  rimAt   = local - dir * dist;
    vec3  seen    = backdrop(toUv(rimAt + dir * min(12.0, max(uHalf.y, 4.0))), 2.2);
    float seenMax = max(max(seen.r, seen.g), seen.b);
    vec3  bounce  = mix(vec3(1.0), seen / max(seenMax, 1e-3), smoothstep(0.06, 0.45, seenMax) * 0.78);
    vec3  rimCol  = mix(vec3(1.0), bounce, down * 0.55);
    rimCol        = mix(rimCol, bounce * 0.82, back * 0.75);

    vec3 spec = rimCol * (rimLine * rimDir * u_light1.x * 0.82 + fresnel * front * (u_light2.z * 2.2 + 0.025) * step(0.001, u_light1.x));
    // Warm caustic inside bottom curved edge
    spec += vec3(1.0, 0.90, 0.82) * smoothstep(0.68, 0.98, depth) * down * u_light1.y * 0.85;
    glass += spec * (vec3(1.0) - clamp(glass, 0.0, 1.0) * 0.30);

    // Restrained spectral shimmer right along the curved lip
    float prismBand = pow(clamp(edge, 0.0, 1.0), 1.8) * rimLine;
    vec3  prismCol  = mix(vec3(0.70, 0.84, 1.0), vec3(1.0, 0.86, 0.72), 0.5 + 0.5 * dot(dir, vec2(-u_lightDir.y, u_lightDir.x)));
    glass = mix(glass, prismCol, clamp(prismBand * uDisp * 0.32, 0.0, 0.24));

    // Bounded press glow
    if (u_glow.w > 0.001) {
        vec2  gd       = (local - u_glow.xy) / max(u_glow.z, 1.0);
        float glowHere = u_glow.w * exp(-dot(gd, gd));
        float g        = (1.0 - exp(-glowHere * 0.42)) * 0.26;
        glass += (vec3(1.0) - clamp(glass, 0.0, 1.0)) * g;
    }

    // Crisp hairline border / outline
    float lineWidth = u_border.w;
    float lineAlpha = step(1e-4, lineWidth) * u_borderAndOut.x;
    if (lineAlpha > 0.0) {
        float borderMix = smoothstep(-lineWidth - aa, -lineWidth + aa, dist) * lineAlpha;
        glass = mix(glass, u_border.rgb, borderMix);
    }
    float outlineWidth = u_borderAndOut.y;
    if (outlineWidth > 0.0 && u_outline.w > 0.0) {
        float outMix = smoothstep(-outlineWidth - aa, -outlineWidth + aa, dist) * u_outline.w;
        glass = mix(glass, u_outline.rgb, outMix);
    }

    vec4 glassCol = vec4(clamp(glass, 0.0, 1.0), 1.0);
    vec4 col      = mix(outsideCol, glassCol, mask) * u_opacity;
    if (col.a < 0.0005)
        discard;
    fragColor   = col;
    mirrorColor = col;
}
)";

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

float lerpf(float a, float b, float t) {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

} // namespace

CLiquidGlassRenderer::~CLiquidGlassRenderer() {
    destroy();
}

void CLiquidGlassRenderer::releaseMonitor(MONITORID id) {
    auto it = m_backdrops.find(id);
    if (it == m_backdrops.end())
        return;
    if (eglGetCurrentContext()) {
        if (it->second.fbo)
            glDeleteFramebuffers(1, &it->second.fbo);
        if (it->second.tex)
            glDeleteTextures(1, &it->second.tex);
    }
    m_backdrops.erase(it);
}

void CLiquidGlassRenderer::destroy() {
    if (eglGetCurrentContext()) {
        for (auto& [id, bd] : m_backdrops) {
            if (bd.fbo)
                glDeleteFramebuffers(1, &bd.fbo);
            if (bd.tex)
                glDeleteTextures(1, &bd.tex);
        }
        if (m_program)
            glDeleteProgram(m_program);
        if (m_vao)
            glDeleteVertexArrays(1, &m_vao);
    }
    m_backdrops.clear();
    m_program     = 0;
    m_vao         = 0;
    m_initialized = false;
    m_failed      = false;
}

bool CLiquidGlassRenderer::ensureInit() {
    if (m_initialized)
        return true;
    if (m_failed || !eglGetCurrentContext())
        return false;

    GLuint vs = compileShader(GL_VERTEX_SHADER, kVertSrc);
    GLuint fs = compileShader(GL_FRAGMENT_SHADER, kFragSrc);
    if (!vs || !fs) {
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
        glDeleteProgram(m_program);
        m_program = 0;
        m_failed  = true;
        return false;
    }

    m_uProj          = glGetUniformLocation(m_program, "u_proj");
    m_uBack          = glGetUniformLocation(m_program, "u_back");
    m_uSizeAndUnit   = glGetUniformLocation(m_program, "u_sizeAndUnit");
    m_uCenterAndHalf = glGetUniformLocation(m_program, "u_centerAndHalf");
    m_uShapeParams   = glGetUniformLocation(m_program, "u_shapeParams");
    m_uOptics1       = glGetUniformLocation(m_program, "u_optics1");
    m_uOptics2       = glGetUniformLocation(m_program, "u_optics2");
    m_uFrostParams   = glGetUniformLocation(m_program, "u_frostParams");
    m_uBendParams    = glGetUniformLocation(m_program, "u_bendParams");
    m_uLight1        = glGetUniformLocation(m_program, "u_light1");
    m_uLight2        = glGetUniformLocation(m_program, "u_light2");
    m_uLightDir      = glGetUniformLocation(m_program, "u_lightDir");
    m_uShadowParams  = glGetUniformLocation(m_program, "u_shadowParams");
    m_uSurface       = glGetUniformLocation(m_program, "u_surface");
    m_uColor         = glGetUniformLocation(m_program, "u_color");
    m_uBorder        = glGetUniformLocation(m_program, "u_border");
    m_uOutline       = glGetUniformLocation(m_program, "u_outline");
    m_uBorderAndOut  = glGetUniformLocation(m_program, "u_borderAndOut");
    m_uGlow          = glGetUniformLocation(m_program, "u_glow");
    m_uOpacity       = glGetUniformLocation(m_program, "u_opacity");
    m_uDpr           = glGetUniformLocation(m_program, "u_dpr");

    GLint prevVao = 0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGenVertexArrays(1, &m_vao);
    glBindVertexArray(prevVao);

    m_initialized = true;
    return true;
}

bool CLiquidGlassRenderer::ensureBackdrop(SMonitorBackdrop& bd, int w, int h) {
    if (bd.fbo && bd.tex && bd.w == w && bd.h == h)
        return true;

    if (bd.fbo) glDeleteFramebuffers(1, &bd.fbo);
    if (bd.tex) glDeleteTextures(1, &bd.tex);
    bd.fbo         = 0;
    bd.tex         = 0;
    bd.w           = 0;
    bd.h           = 0;
    bd.initialized = false;

    glGenTextures(1, &bd.tex);
    glBindTexture(GL_TEXTURE_2D, bd.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

    glGenFramebuffers(1, &bd.fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, bd.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, bd.tex, 0);

    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        glDeleteFramebuffers(1, &bd.fbo);
        glDeleteTextures(1, &bd.tex);
        bd.fbo = 0;
        bd.tex = 0;
        return false;
    }

    bd.w = w;
    bd.h = h;
    return true;
}

SLiquidGlassStyle CLiquidGlassRenderer::frameStyle(const CBox& box, float radius, bool isLight,
                                                   bool hasProbe, float probeR, float probeG, float probeB,
                                                   float hoverT, float expandT, float pressT,
                                                   const Vector2D& pressOffset, float alpha) {
    SLiquidGlassStyle s;
    s.logicalBox = box;
    s.radius     = radius;
    s.opacity    = std::clamp(alpha, 0.0f, 1.0f);
    s.designUnit = 1.0f;
    s.darkMode   = !isLight;
    s.textured   = true;

    const float wake = std::max(hoverT, expandT);

    // Optical parameters scale smoothly with capsule thickness so both the thin resting pill
    // and the expanded right-click menu exhibit genuine Liquid Glass bevel, Fresnel & refraction.
    s.bevel      = lerpf(lerpf(3.8f, 5.2f, hoverT), 15.0f, expandT);
    s.refract    = lerpf(lerpf(6.5f, 9.5f, hoverT), 18.0f, expandT);
    s.magnify    = lerpf(0.10f, 0.14f, wake);
    s.dispersion = lerpf(lerpf(0.46f, 0.52f, hoverT), 0.30f, expandT);
    s.bendCurve  = lerpf(1.45f, 1.55f, expandT);
    s.edgeBand   = lerpf(0.75f, 0.42f, expandT);
    s.saturation = 1.22f;

    s.blurCenter = lerpf(0.35f, 0.85f, expandT);
    s.blurEdge   = lerpf(1.30f, 1.90f, expandT);
    s.frostBlur  = expandT * 5.2f;
    s.frostMix   = expandT * 0.82f;
    s.frostEdge  = 0.28f;

    if (isLight) {
        // Editorial Light ("Paper") tokens from LiquidGlassTheme.qml
        s.surfaceR = 0.95f; s.surfaceG = 0.95f; s.surfaceB = 0.955f;
        const float baseR = 0.98f, baseG = 0.98f, baseB = 0.99f;
        if (hasProbe) {
            s.colorR = lerpf(baseR, std::clamp(probeR * 0.82f, 0.0f, 1.0f), 0.16f);
            s.colorG = lerpf(baseG, std::clamp(probeG * 0.82f, 0.0f, 1.0f), 0.16f);
            s.colorB = lerpf(baseB, std::clamp(probeB * 0.82f, 0.0f, 1.0f), 0.16f);
        } else {
            s.colorR = baseR; s.colorG = baseG; s.colorB = baseB;
        }
        // Dark-enough tint on light chrome so the resting pill remains crisply legible
        s.frost        = lerpf(lerpf(0.34f, 0.44f, hoverT), 0.42f, expandT);
        s.rim          = lerpf(lerpf(0.82f, 0.96f, hoverT), 0.84f, expandT);
        s.topRefl      = lerpf(0.30f, 0.22f, expandT);
        s.topBase      = 0.03f;
        s.fresnel      = lerpf(0.07f, 0.05f, expandT);
        s.caustic      = lerpf(0.14f, 0.11f, expandT);
        s.inner        = lerpf(0.11f, 0.08f, expandT);
        s.outlineAlpha = lerpf(lerpf(0.24f, 0.28f, hoverT), 0.16f, expandT);
        s.shadow       = lerpf(lerpf(0.14f, 0.18f, hoverT), 0.22f, expandT);
    } else {
        // Editorial Dark ("Aurora") tokens from LiquidGlassTheme.qml
        s.surfaceR = 0.08f; s.surfaceG = 0.08f; s.surfaceB = 0.09f;
        const float baseR = 0.15f, baseG = 0.15f, baseB = 0.17f;
        if (hasProbe) {
            s.colorR = lerpf(baseR, std::clamp(probeR * 1.15f + 0.14f, 0.0f, 1.0f), 0.22f);
            s.colorG = lerpf(baseG, std::clamp(probeG * 1.15f + 0.14f, 0.0f, 1.0f), 0.22f);
            s.colorB = lerpf(baseB, std::clamp(probeB * 1.15f + 0.16f, 0.0f, 1.0f), 0.22f);
        } else {
            s.colorR = baseR; s.colorG = baseG; s.colorB = baseB;
        }
        s.frost        = lerpf(lerpf(0.26f, 0.34f, hoverT), 0.24f, expandT);
        s.rim          = lerpf(lerpf(0.88f, 1.00f, hoverT), 0.88f, expandT);
        s.topRefl      = lerpf(lerpf(0.32f, 0.40f, hoverT), 0.26f, expandT);
        s.topBase      = 0.04f;
        s.fresnel      = lerpf(0.08f, 0.055f, expandT);
        s.caustic      = lerpf(0.18f, 0.12f, expandT);
        s.inner        = lerpf(0.10f, 0.09f, expandT);
        s.outlineAlpha = lerpf(0.22f, 0.18f, expandT);
        s.shadow       = lerpf(lerpf(0.20f, 0.24f, hoverT), 0.32f, expandT);
    }

    s.rimWidth     = lerpf(0.95f, 1.05f, expandT);
    s.borderWidth  = lerpf(0.65f, 0.85f, expandT);
    s.borderAlpha  = isLight ? lerpf(0.22f, 0.28f, wake) : lerpf(0.20f, 0.26f, wake);
    s.outlineWidth = 0.65f;

    s.shadowSoft   = lerpf(lerpf(5.0f, 7.0f, hoverT), 15.0f, expandT);
    s.shadowOffset = lerpf(lerpf(1.5f, 2.5f, hoverT), 6.0f, expandT);

    s.padX      = lerpf(10.0f, 24.0f, expandT);
    s.padTop    = lerpf(7.0f, 16.0f, expandT);
    s.padBottom = lerpf(11.0f, 28.0f, expandT);

    s.glowX   = static_cast<float>(pressOffset.x);
    s.glowY   = static_cast<float>(pressOffset.y);
    s.glowR   = lerpf(28.0f, 46.0f, expandT);
    s.glowAmt = std::clamp(pressT * 0.9f + hoverT * 0.22f * (1.0f - expandT), 0.0f, 1.2f);

    return s;
}

SLiquidGlassStyle CLiquidGlassRenderer::zonePreviewStyle(const CBox& box, float radius, bool isLight,
                                                         bool isHide, bool isTopTile, float alpha) {
    SLiquidGlassStyle s;
    s.logicalBox = box;
    s.radius     = radius;
    s.opacity    = std::clamp(alpha, 0.0f, 1.0f);
    s.designUnit = 1.0f;
    s.darkMode   = !isLight;
    s.textured   = true;

    s.bevel      = isHide ? 6.0f : 26.0f;
    s.refract    = isHide ? 10.0f : 16.0f;
    s.magnify    = 0.04f;
    s.dispersion = isHide ? 0.36f : 0.24f;
    s.bendCurve  = 1.6f;
    s.edgeBand   = isHide ? 0.7f : 0.22f;
    s.saturation = 1.15f;

    s.blurCenter = 0.8f;
    s.blurEdge   = 1.6f;
    s.frostBlur  = 0.0f;
    s.frostMix   = 0.0f;

    if (isHide) {
        s.colorR = 0.92f; s.colorG = 0.68f; s.colorB = 0.44f;
        s.frost  = 0.28f;
    } else if (isTopTile) {
        s.colorR = 0.62f; s.colorG = 0.86f; s.colorB = 0.78f;
        s.frost  = 0.14f;
    } else {
        s.colorR = 0.56f; s.colorG = 0.74f; s.colorB = 0.98f;
        s.frost  = 0.16f;
    }

    s.surfaceR     = isLight ? 0.95f : 0.08f;
    s.surfaceG     = isLight ? 0.95f : 0.08f;
    s.surfaceB     = isLight ? 0.96f : 0.09f;
    s.rim          = 0.88f;
    s.rimWidth     = 1.15f;
    s.fresnel      = 0.06f;
    s.topRefl      = 0.16f;
    s.topBase      = 0.01f;
    s.caustic      = 0.12f;
    s.inner        = 0.05f;
    s.borderWidth  = 1.2f;
    s.borderAlpha  = 0.38f;
    s.outlineWidth = 0.6f;
    s.outlineAlpha = 0.12f;
    s.shadow       = isHide ? 0.22f : 0.12f;
    s.shadowSoft   = isHide ? 10.0f : 18.0f;
    s.shadowOffset = isHide ? 2.0f : 6.0f;
    s.padX         = isHide ? 18.0f : 12.0f;
    s.padTop       = isHide ? 14.0f : 10.0f;
    s.padBottom    = isHide ? 18.0f : 14.0f;
    return s;
}

void CLiquidGlassRenderer::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const SLiquidGlassStyle& s) {
    if (!monitor || !Render::GL::g_pHyprOpenGL || !g_pHyprRenderer || !ctx.m_data.currentFB)
        return;
    if (s.opacity <= 0.001f || s.logicalBox.width < 1.0 || s.logicalBox.height < 1.0)
        return;
    if (!eglGetCurrentContext() || !ensureInit())
        return;

    const CBox logPad = s.paddedLogicalBox();
    CBox       phys   = logPad;
    phys.translate(-monitor->m_position);
    phys.scale(monitor->m_scale);
    phys.round();
    ctx.m_data.renderModif.applyToBox(phys);
    if (phys.width < 1.0 || phys.height < 1.0)
        return;

    CRegion damage = ctx.m_data.damage;
    damage.intersect(CRegion{phys});
    if (damage.empty())
        return;

    auto*        glFb  = dynamic_cast<Render::GL::CGLFramebuffer*>(ctx.m_data.currentFB.get());
    const GLuint srcFB = glFb ? glFb->getFBID() : 0;
    const int    fbW   = static_cast<int>(ctx.m_data.currentFB->m_size.x);
    const int    fbH   = static_cast<int>(ctx.m_data.currentFB->m_size.y);
    if (!srcFB || fbW <= 0 || fbH <= 0)
        return;

    // Save GL state touched by backdrop blit & shader draw
    GLint           prevReadFB = 0, prevDrawFB = 0, prevProg = 0, prevVao = 0, prevActiveTex = 0, prevTex2D = 0;
    GLint           prevViewport[4] = {0, 0, 0, 0};
    GLint           prevScissor[4]  = {0, 0, 0, 0};
    GLint           prevSrcRgb = 0, prevDstRgb = 0, prevSrcA = 0, prevDstA = 0;
    const GLboolean wasScissor = glIsEnabled(GL_SCISSOR_TEST);
    const GLboolean wasBlend   = glIsEnabled(GL_BLEND);

    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFB);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &prevDrawFB);
    glGetIntegerv(GL_CURRENT_PROGRAM, &prevProg);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &prevVao);
    glGetIntegerv(GL_ACTIVE_TEXTURE, &prevActiveTex);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex2D);
    glGetIntegerv(GL_VIEWPORT, prevViewport);
    glGetIntegerv(GL_SCISSOR_BOX, prevScissor);
    glGetIntegerv(GL_BLEND_SRC_RGB, &prevSrcRgb);
    glGetIntegerv(GL_BLEND_DST_RGB, &prevDstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA, &prevSrcA);
    glGetIntegerv(GL_BLEND_DST_ALPHA, &prevDstA);

    auto restoreState = [&]() {
        glBindTexture(GL_TEXTURE_2D, prevTex2D);
        glActiveTexture(prevActiveTex);
        glBindVertexArray(prevVao);
        glUseProgram(prevProg);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFB);
        glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);
        glBlendFuncSeparate(prevSrcRgb, prevDstRgb, prevSrcA, prevDstA);
        if (wasBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
        if (wasScissor) {
            Render::GL::g_pHyprOpenGL->setCapStatus(GL_SCISSOR_TEST, true);
            glScissor(prevScissor[0], prevScissor[1], prevScissor[2], prevScissor[3]);
        } else {
            Render::GL::g_pHyprOpenGL->disableScissor();
        }
    };

    auto& bd = m_backdrops[monitor->m_id];
    if (!ensureBackdrop(bd, fbW, fbH)) {
        restoreState();
        return;
    }

    Render::GL::g_pHyprOpenGL->disableScissor();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, srcFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, bd.fbo);
    if (glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE ||
        glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        restoreState();
        return;
    }

    if (!bd.initialized) {
        glBlitFramebuffer(0, 0, fbW, fbH, 0, 0, fbW, fbH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        bd.initialized = true;
    } else {
        for (const auto& rect : ctx.m_data.damage.getRects()) {
            const double rw = static_cast<double>(rect.x2 - rect.x1);
            const double rh = static_cast<double>(rect.y2 - rect.y1);
            if (rw <= 0.0 || rh <= 0.0)
                continue;
            CBox       dmgBox{static_cast<double>(rect.x1), static_cast<double>(rect.y1), rw, rh};
            const auto proj = g_pHyprRenderer->projectBoxToTarget(ctx, dmgBox, HYPRUTILS_TRANSFORM_NORMAL).getMatrix();
            const float corners[4][2] = {{0.f, 0.f}, {1.f, 0.f}, {0.f, 1.f}, {1.f, 1.f}};
            int minX = fbW, minY = fbH, maxX = 0, maxY = 0;
            for (const auto& c : corners) {
                const float nx = proj[0] * c[0] + proj[1] * c[1] + proj[2];
                const float ny = proj[3] * c[0] + proj[4] * c[1] + proj[5];
                const int   px = static_cast<int>(std::lround((nx * 0.5f + 0.5f) * fbW));
                const int   py = static_cast<int>(std::lround((ny * 0.5f + 0.5f) * fbH));
                minX = std::min(minX, px);
                minY = std::min(minY, py);
                maxX = std::max(maxX, px);
                maxY = std::max(maxY, py);
            }
            minX = std::clamp(minX, 0, fbW);
            minY = std::clamp(minY, 0, fbH);
            maxX = std::clamp(maxX, 0, fbW);
            maxY = std::clamp(maxY, 0, fbH);
            if (maxX > minX && maxY > minY)
                glBlitFramebuffer(minX, minY, maxX, maxY, minX, minY, maxX, maxY, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        }
    }

    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, bd.tex);
    glGenerateMipmap(GL_TEXTURE_2D);

    glBindFramebuffer(GL_READ_FRAMEBUFFER, prevReadFB);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, prevDrawFB);
    glViewport(prevViewport[0], prevViewport[1], prevViewport[2], prevViewport[3]);

    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glUseProgram(m_program);
    glBindVertexArray(m_vao);
    glUniform1i(m_uBack, 0);

    const float dpr       = std::max(static_cast<float>(monitor->m_scale), 1.0f);
    const float u         = std::max(s.designUnit, 0.2f);
    const float hx        = static_cast<float>(s.logicalBox.width) * 0.5f;
    const float hy        = static_cast<float>(s.logicalBox.height) * 0.5f;
    const float maxR      = std::max(0.0f, std::min(hx, hy));
    const float blurShift = s.blurShift + std::log2(std::max((u * dpr) / 2.27f, 1e-3f));

    const Mat3x3 projMat = g_pHyprRenderer->projectBoxToTarget(ctx, phys, HYPRUTILS_TRANSFORM_NORMAL);
    const auto   proj    = projMat.getMatrix();

    glUniformMatrix3fv(m_uProj, 1, GL_TRUE, proj.data());
    glUniform4f(m_uSizeAndUnit, static_cast<float>(logPad.width), static_cast<float>(logPad.height), u, 1.0f / (u * dpr));
    glUniform4f(m_uCenterAndHalf, (s.padX + hx) / u, (s.padTop + hy) / u, std::max(hx / u, 0.5f), std::max(hy / u, 0.5f));
    glUniform4f(m_uShapeParams, std::min(s.radius, maxR) / u, s.bevel, 1.0f / u, 0.0f);
    glUniform4f(m_uOptics1, s.textured ? 1.0f : 0.0f, s.refract, s.magnify, s.dispersion);
    glUniform4f(m_uOptics2, s.blurCenter, s.blurEdge, blurShift, s.saturation);
    glUniform4f(m_uFrostParams, s.frost, s.frostBlur / u, s.frostMix, s.frostEdge);
    glUniform4f(m_uBendParams, s.bendCurve, s.edgeBand, 0.0f, 0.0f);
    glUniform4f(m_uLight1, s.rim, s.caustic, s.inner, s.topRefl);
    glUniform4f(m_uLight2, s.topBase, s.rimWidth, s.fresnel, s.lightMix);
    glUniform2f(m_uLightDir, std::cos(s.lightAngle), std::sin(s.lightAngle));
    glUniform4f(m_uShadowParams, s.shadow, s.shadowSoft, s.shadowOffset, 0.0f);
    glUniform3f(m_uSurface, s.surfaceR, s.surfaceG, s.surfaceB);
    glUniform3f(m_uColor, s.colorR, s.colorG, s.colorB);
    glUniform4f(m_uBorder, 1.0f, 1.0f, 1.0f, s.borderWidth / u);
    glUniform4f(m_uOutline, s.darkMode ? 0.0f : 0.08f, s.darkMode ? 0.0f : 0.08f, s.darkMode ? 0.0f : 0.09f, s.outlineAlpha);
    glUniform2f(m_uBorderAndOut, s.borderAlpha, s.outlineWidth / u);
    glUniform4f(m_uGlow, s.glowX, s.glowY, s.glowR, s.glowAmt);
    glUniform1f(m_uOpacity, s.opacity);
    glUniform1f(m_uDpr, dpr);

    for (const auto& rect : damage.getRects()) {
        Render::GL::g_pHyprOpenGL->scissor(ctx, &rect, false);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }

    restoreState();
}
