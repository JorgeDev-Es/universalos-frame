#pragma once

#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <hyprland/src/desktop/DesktopTypes.hpp>

struct SSurfaceProbeResult {
    bool  valid       = false;
    bool  isLight     = false;
    float luminance   = 0.f;
    float r           = 0.f;
    float g           = 0.f;
    float b           = 0.f;
};

class CSurfaceProber {
  public:
    ~CSurfaceProber();

    SSurfaceProbeResult step(PHLWINDOW window);

  private:
    bool ensureInit();

    GLuint m_prog2D      = 0;
    GLuint m_progExt     = 0;
    GLuint m_fbo         = 0;
    GLuint m_tex         = 0;
    GLuint m_vao         = 0;

    GLint  m_uTex2D      = -1;
    GLint  m_uUv2D       = -1;
    GLint  m_uOpaque2D   = -1;

    GLint  m_uTexExt     = -1;
    GLint  m_uUvExt      = -1;
    GLint  m_uOpaqueExt  = -1;

    bool   m_initialized = false;
    bool   m_failed      = false;
};
