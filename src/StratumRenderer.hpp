#pragma once

#include <GLES3/gl32.h>
#include <string>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/helpers/math/Math.hpp>
#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Context.hpp>

struct SStratumPalette {
    bool       isLight = false;
    CHyprColor customRest;
    CHyprColor customMain;
    CHyprColor customRisk;
    bool       hasCustom = false;
};

class CStratumControlRenderer {
  public:
    ~CStratumControlRenderer();

    // Order left -> right: Minimize/Restore (hide/reopen), Maximize (fill), Close
    void draw(Render::CRenderContext& ctx, PHLMONITOR monitor, const CBox& logicalQuad,
              float frameAlpha, float glyphScale, const SStratumPalette& palette,
              float hotMin, float hotMax, float hotClose,
              float pressMin, float pressMax, float pressClose,
              bool isMaximized, bool isHiddenWs);

  private:
    bool ensureInit();
    void resolveColors(const SStratumPalette& palette);

    GLuint m_program       = 0;
    GLuint m_vao           = 0;
    GLint  m_uProj         = -1;
    GLint  m_uLogSize      = -1;
    GLint  m_uScale        = -1;
    GLint  m_uFrameA       = -1;
    GLint  m_uGlyphScale   = -1;
    GLint  m_uIsLight      = -1;
    GLint  m_uHot          = -1;
    GLint  m_uPress        = -1;
    GLint  m_uInkRestLin   = -1;
    GLint  m_uInkMainLin   = -1;
    GLint  m_uRiskLin      = -1;
    GLint  m_uMaxd         = -1;
    GLint  m_uIsHidden     = -1;

    bool        m_initialized = false;
    bool        m_failed      = false;
    std::string m_diag        = "uninit";

  public:
    const std::string& diag() const { return m_diag; }

    float m_inkRestLin[3] = {0.f, 0.f, 0.f};
    float m_inkMainLin[3] = {0.f, 0.f, 0.f};
    float m_riskLin[3]    = {0.f, 0.f, 0.f};
};
