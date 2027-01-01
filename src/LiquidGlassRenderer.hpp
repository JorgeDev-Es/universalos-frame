#pragma once

#include <GLES3/gl32.h>
#include <unordered_map>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/render/Context.hpp>

struct SLiquidGlassStyle {
    CBox  logicalBox;
    float radius       = 3.0f;
    float opacity      = 1.0f;
    float designUnit   = 1.0f;
    bool  darkMode     = true;
    bool  textured     = true;

    // Optical refraction & lens profile
    float refract      = 10.0f;
    float magnify      = 0.12f;
    float dispersion   = 0.28f;
    float bevel        = 6.0f;
    float bendCurve    = 1.5f;
    float edgeBand     = 0.45f;
    float saturation   = 1.18f;

    // Blur & frost (32-tap Vogel spiral activates smoothly when frostBlur > 0)
    float blurCenter   = 0.4f;
    float blurEdge     = 1.4f;
    float blurShift    = 0.0f;
    float frost        = 0.18f;
    float frostBlur    = 0.0f;
    float frostMix     = 0.0f;
    float frostEdge    = 0.30f;

    // Lighting, Fresnel rim & caustics
    float rim          = 0.85f;
    float rimWidth     = 1.0f;
    float fresnel      = 0.05f;
    float lightMix     = 0.72f;
    float lightAngle   = -0.78f;
    float caustic      = 0.12f;
    float inner        = 0.09f;
    float topRefl      = 0.24f;
    float topBase      = 0.02f;

    // Soft drop shadow
    float shadow       = 0.18f;
    float shadowSoft   = 10.0f;
    float shadowOffset = 3.0f;

    // Fine border & outline
    float borderWidth  = 0.0f;
    float borderAlpha  = 0.0f;
    float outlineWidth = 0.65f;
    float outlineAlpha = 0.18f;

    // Material colors (sRGB)
    float surfaceR = 0.08f, surfaceG = 0.08f, surfaceB = 0.09f;
    float colorR   = 0.10f, colorG   = 0.10f, colorB   = 0.12f;

    // Optional interactive press glow (center in design units relative to box center)
    float glowX = 0.0f, glowY = 0.0f, glowR = 40.0f, glowAmt = 0.0f;

    // Shadow padding in logical px
    float padX      = 12.0f;
    float padTop    = 10.0f;
    float padBottom = 14.0f;

    CBox paddedLogicalBox() const {
        return CBox{
            logicalBox.x - padX,
            logicalBox.y - padTop,
            logicalBox.width + padX * 2.0,
            logicalBox.height + padTop + padBottom,
        };
    }
};

class CLiquidGlassRenderer {
  public:
    ~CLiquidGlassRenderer();

    void draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const SLiquidGlassStyle& style);
    void releaseMonitor(MONITORID id);
    void destroy();

    // Morphing preset matching universalos-liquid-glass Editorial Light / Dark tokens
    static SLiquidGlassStyle frameStyle(const CBox& box, float radius, bool isLight,
                                        bool hasProbe, float probeR, float probeG, float probeB,
                                        float hoverT, float expandT, float pressT,
                                        const Vector2D& pressOffset, float alpha);

    static SLiquidGlassStyle zonePreviewStyle(const CBox& box, float radius, bool isLight,
                                              bool isHide, bool isTopTile, float alpha);

  private:
    struct SMonitorBackdrop {
        GLuint fbo         = 0;
        GLuint tex         = 0;
        int    w           = 0;
        int    h           = 0;
        bool   initialized = false;
    };

    bool ensureInit();
    bool ensureBackdrop(SMonitorBackdrop& bd, int w, int h);

    std::unordered_map<MONITORID, SMonitorBackdrop> m_backdrops;
    GLuint m_program       = 0;
    GLuint m_vao           = 0;
    GLint  m_uProj         = -1;
    GLint  m_uBack         = -1;
    GLint  m_uSizeAndUnit  = -1;
    GLint  m_uCenterAndHalf = -1;
    GLint  m_uShapeParams  = -1;
    GLint  m_uOptics1      = -1;
    GLint  m_uOptics2      = -1;
    GLint  m_uFrostParams  = -1;
    GLint  m_uBendParams   = -1;
    GLint  m_uLight1       = -1;
    GLint  m_uLight2       = -1;
    GLint  m_uLightDir     = -1;
    GLint  m_uShadowParams = -1;
    GLint  m_uSurface      = -1;
    GLint  m_uColor        = -1;
    GLint  m_uBorder       = -1;
    GLint  m_uOutline      = -1;
    GLint  m_uBorderAndOut = -1;
    GLint  m_uGlow         = -1;
    GLint  m_uOpacity      = -1;
    GLint  m_uDpr          = -1;

    bool m_initialized = false;
    bool m_failed      = false;
};
