#pragma once

#include "StratumRenderer.hpp"
#include "SurfaceProber.hpp"

#include <chrono>
#include <deque>
#include <optional>
#include <string>
#include <vector>

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/render/Framebuffer.hpp>
#include <hyprland/src/render/decorations/IHyprWindowDecoration.hpp>
#include <hyprland/src/render/pass/PassElement.hpp>

class CUniversalOSGrip;

enum class EGripZone : uint8_t {
    None = 0,
    Close,
    Hide,
    Left,
    Right,
};

enum class EGripState : uint8_t {
    Idle = 0,
    Dragging,
    Folding,
    Held,
    Restoring,
};

enum class EHeldKind : uint8_t {
    None = 0,
    Closed,
    Hidden,
};

class CGripPass : public IPassElement {
  public:
    CGripPass(CUniversalOSGrip* grip, PHLMONITOR monitor, float alpha);
    ~CGripPass() override = default;

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override;
    bool                          needsLiveBlur(Render::CRenderContext& ctx) override { return false; }
    bool                          needsPrecomputeBlur(Render::CRenderContext& ctx) override { return false; }
    const char*                   passName() override { return "CUniversalOSGripPass"; }
    ePassElementType              type() override { return EK_CUSTOM; }
    std::optional<CBox>           boundingBox(Render::CRenderContext& ctx) override;

  private:
    CUniversalOSGrip* m_grip    = nullptr;
    PHLMONITOR  m_monitor;
    float       m_alpha   = 1.f;
};

class CFlightPass : public IPassElement {
  public:
    CFlightPass(CUniversalOSGrip* grip, PHLMONITOR monitor);
    ~CFlightPass() override = default;

    std::vector<UP<IPassElement>> draw(Render::CRenderContext& ctx) override;
    bool                          needsLiveBlur(Render::CRenderContext& ctx) override { return false; }
    bool                          needsPrecomputeBlur(Render::CRenderContext& ctx) override { return false; }
    const char*                   passName() override { return "CUniversalOSFlightPass"; }
    ePassElementType              type() override { return EK_CUSTOM; }
    std::optional<CBox>           boundingBox(Render::CRenderContext& ctx) override { return std::nullopt; }

  private:
    CUniversalOSGrip* m_grip = nullptr;
    PHLMONITOR  m_monitor;
};

class CUniversalOSGrip : public IHyprWindowDecoration {
  public:
    explicit CUniversalOSGrip(PHLWINDOW window);
    ~CUniversalOSGrip() override;

    SDecorationPositioningInfo getPositioningInfo() override;
    void                       onPositioningReply(const SDecorationPositioningReply& reply) override {}
    void                       draw(Render::CRenderContext& ctx, PHLMONITOR monitor, float const& a,
                                    const Render::SWindowRenderPresentation& presentation) override;
    eDecorationType            getDecorationType() override { return DECORATION_CUSTOM; }
    void                       updateWindow(PHLWINDOW window) override;
    void                       damageEntire() override;
    eDecorationLayer           getDecorationLayer() override { return DECORATION_LAYER_OVER; }
    uint64_t                   getDecorationFlags() override { return DECORATION_PART_OF_MAIN_WINDOW | DECORATION_NON_SOLID; }
    std::string                getDisplayName() override { return "UniversalOSGrip"; }

    void        renderPass(Render::CRenderContext& ctx, PHLMONITOR monitor, float alpha);
    void        renderFlight(Render::CRenderContext& ctx, PHLMONITOR monitor);

    bool        shown() const;
    bool        barActive() const;
    bool        canHit() const;
    bool        sideAllowed(PHLWINDOW window) const;
    bool        inTopBand(const Vector2D& pos) const;
    int         hitDisc(const Vector2D& pos) const; // -1 none, 0 close, 1 hide, 2 fill
    bool        isOnVisibleWorkspace() const;

    PHLMONITOR  monitor() const;
    CBox        windowGlobal() const;
    CBox        trioGlobal() const;
    CBox        ctrlQuadGlobal() const;

    void        updateHover(const Vector2D& pos);
    void        clearHover();

    void        dragStart(PHLWINDOW window, const Vector2D& pos);
    void        onMove(const Vector2D& pos);
    void        dragEnd(PHLWINDOW window, const Vector2D& pos);

    void        fold(PHLWINDOW window, EGripZone zone);
    void        finishFold(PHLWINDOW window);
    void        restore(PHLWINDOW window, bool focus = true);
    void        side(PHLWINDOW window, bool left);
    bool        unside();
    void        fill(PHLWINDOW window);
    void        takeHome(PHLWINDOW window);
    void        placeAt(PHLWINDOW window, const Vector2D& pos, const Vector2D& size);
    void        settle(PHLWINDOW window);
    void        followLayout(PHLWINDOW window);

    void        setTarget(EGripZone kind, const CBox& box);
    void        tick(double dt);
    void        demo(const std::string& kind, double duration = 0.6);

    std::string heldJson() const;
    std::string probeJson() const;
    std::string addressHex() const;

    EGripState  state() const { return m_state; }
    EGripZone   zone() const { return m_zone; }
    EHeldKind   heldKind() const { return m_heldKind; }
    bool        hasPendingFold() const { return m_state == EGripState::Folding; }

    void        setPressedDisc(int idx) { m_pressedDisc = idx; damageTrio(); }
    int         pressedDisc() const { return m_pressedDisc; }

    void        setRightMenuPressed(bool v) { m_rightMenuDown = v; }
    bool        rightMenuPressed() const { return m_rightMenuDown; }

    PHLWINDOW   window() const { return m_win.lock(); }

  private:
    void            damageTrio();
    void            damageDragLines();
    void            damageSplitPreview();
    SStratumPalette effectivePalette() const;
    void            syncClassCache();
    EGripZone       zoneForPos(const Vector2D& pos) const;

    PHLWINDOWREF    m_win;
    std::string     m_cachedClass;
    std::string     m_cachedTitle;

    EGripState      m_state         = EGripState::Idle;
    EHeldKind       m_heldKind      = EHeldKind::None;
    EGripZone       m_zone          = EGripZone::None;
    EGripZone       m_foldZone      = EGripZone::None;

    bool            m_hovered       = false;
    bool            m_hoverSent     = false;
    int             m_hoverDisc     = -1;
    int             m_pressedDisc   = -1;
    bool            m_rightMenuDown = false;

    Vector2D        m_dragStartPos;
    Vector2D        m_dragCurPos;
    Vector2D        m_winStartPos;
    Vector2D        m_winStartSize;
    bool            m_dragWasFloating = false;
    std::deque<std::pair<Vector2D, std::chrono::steady_clock::time_point>> m_velocitySamples;

    // Saved geometry for unside / restore
    bool            m_hasSavedSide  = false;
    Vector2D        m_savedPos;
    Vector2D        m_savedSize;
    bool            m_savedFloating = false;

    // Flight animation state
    SP<Render::IFramebuffer> m_flightFB;
    CBox                     m_flightFrom;
    CBox                     m_flightTo;
    double                   m_flightT        = 0.0;
    double                   m_flightDuration = 0.24;
    bool                     m_hasTargetHide  = false;
    CBox                     m_targetHideBox;
    bool                     m_hasTargetClose = false;
    CBox                     m_targetCloseBox;

    // Demo animation
    bool                     m_inDemo         = false;
    std::string              m_demoKind;
    double                   m_demoT          = 0.0;
    double                   m_demoDuration   = 0.6;

    // Chameleon probe
    SSurfaceProbeResult      m_probe;
    bool                     m_probeDirty     = true;
};

extern std::vector<CUniversalOSGrip*> g_grips;
extern CStratumControlRenderer  g_stratumRenderer;
extern CSurfaceProber           g_surfaceProber;
extern double                   g_slowmo;

void        postGripEvent(const std::string& data);
CUniversalOSGrip* findGripByWindow(PHLWINDOW w);
CUniversalOSGrip* findGripByAddress(const std::string& addr);
std::string formatAddressHex(PHLWINDOW w);
