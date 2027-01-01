#pragma once

#include "LiquidGlassRenderer.hpp"
#include "StratumRenderer.hpp"
#include "SurfaceProber.hpp"

#include <chrono>
#include <deque>
#include <functional>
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
    Top,    // Return floating window to tile mode
    Hide,   // Minimize to special:universalos-hidden
    Left,   // Tile on left side
    Right,  // Tile on right side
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
    CUniversalOSGrip* m_grip  = nullptr;
    PHLMONITOR        m_monitor;
    float             m_alpha = 1.f;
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
    PHLMONITOR        m_monitor;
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
    bool        inMenuBox(const Vector2D& pos) const;
    int         hitMenuButton(const Vector2D& pos) const; // -1 none, 0 hide, 1 fill, 2 close
    bool        isOnVisibleWorkspace() const;
    bool        isInHiddenWorkspace() const;
    bool        isHiddenSpecialVisible() const;
    bool        isMenuOpen() const { return m_menuOpen; }
    bool        hasZonePreview() const { return m_zone != EGripZone::None || m_zoneT > 0.01f; }

    PHLMONITOR  monitor() const;
    CBox        windowGlobal() const;
    CBox        pillBoxGlobal() const;
    CBox        hitBandGlobal() const;
    CBox        menuBoxGlobal() const;
    CBox        visualPaddedGlobal() const;

    void        updateHover(const Vector2D& pos);
    void        clearHover();
    void        setPressed(bool down, const Vector2D& pos = {});
    void        setPressedMenuBtn(int idx);
    int         pressedMenuBtn() const { return m_pressedBtn; }

    void        openMenu();
    void        closeMenu();
    void        toggleMenu();
    void        activateMenuButton(int idx);

    void        doubleClick(PHLWINDOW window);

    void        dragStart(PHLWINDOW window, const Vector2D& pos, bool superHeld = false);
    void        setSuperDrag(bool superHeld, const Vector2D& pos);
    void        onMove(const Vector2D& pos);
    void        dragEnd(PHLWINDOW window, const Vector2D& pos);

    void        fold(PHLWINDOW window, EGripZone zone);
    void        finishFold(PHLWINDOW window);
    void        restore(PHLWINDOW window, bool focus = true, bool forceTile = false);
    void        onMovedToWorkspace(PHLWORKSPACE ws);
    void        tile(PHLWINDOW window, PHLMONITOR targetMon = nullptr, bool maximize = false);
    void        side(PHLWINDOW window, bool left, PHLMONITOR targetMon = nullptr);
    bool        unside();
    void        fill(PHLWINDOW window);
    void        closeWin(PHLWINDOW window);
    void        takeHome(PHLWINDOW window);
    void        placeAt(PHLWINDOW window, const Vector2D& pos, const Vector2D& size);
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

    PHLWINDOW   window() const { return m_win.lock(); }

  private:
    void            damagePill();
    void            damageSplitPreview();
    SStratumPalette effectivePalette() const;
    void            syncClassCache();
    EGripZone       zoneForPos(const Vector2D& pos) const;
    CBox            zonePreviewBox(PHLMONITOR m, EGripZone z) const;
    int             countOtherTiledWindows(PHLWORKSPACE ws) const;
    void            closeHiddenOverlayIfEmpty(PHLMONITOR m, PHLWORKSPACE hiddenWs, PHLWINDOW excluding);
    void            repositionTileAt(PHLWINDOW window, const Vector2D& pos);

    PHLWINDOWREF    m_win;
    std::string     m_cachedClass;
    std::string     m_cachedTitle;

    EGripState      m_state       = EGripState::Idle;
    EHeldKind       m_heldKind    = EHeldKind::None;
    EGripZone       m_zone        = EGripZone::None;
    EGripZone       m_lastZone    = EGripZone::None;
    EGripZone       m_foldZone    = EGripZone::None;

    bool            m_hovered     = false;
    bool            m_hoverSent   = false;
    bool            m_pressed     = false;
    bool            m_menuOpen    = false;
    int             m_hoverBtn    = -1; // 0 min, 1 max, 2 close
    int             m_pressedBtn  = -1;

    // Smooth visual transition weights (0..1)
    float           m_hoverT      = 0.f;
    float           m_pressT      = 0.f;
    float           m_expandT     = 0.f;
    float           m_btnHoverT[3] = {0.f, 0.f, 0.f};
    float           m_btnPressT[3] = {0.f, 0.f, 0.f};
    float           m_zoneT       = 0.f;
    Vector2D        m_pressOffset;
    CBox            m_lastVisualBox;
    bool            m_hasLastVisualBox = false;

    Vector2D        m_dragStartPos;
    Vector2D        m_dragCurPos;
    Vector2D        m_grabOffset;
    Vector2D        m_dragSize;
    Vector2D        m_winStartPos;
    Vector2D        m_winStartSize;
    bool            m_dragWasFloating  = false;
    bool            m_dragWasMaximized = false;
    bool            m_superTileMode    = false;
    Vector2D        m_superSavedFloatSize;
    PHLWINDOWREF    m_lastSwapTarget;
    Vector2D        m_lastSwapPos;
    std::deque<std::pair<Vector2D, std::chrono::steady_clock::time_point>> m_velocitySamples;

    // Saved geometry for unside / unmaximize tear-off
    bool            m_hasSavedSide    = false;
    Vector2D        m_savedPos;
    Vector2D        m_savedSize;
    bool            m_savedFloating   = false;
    bool            m_hasSavedPreMax  = false;
    Vector2D        m_savedPreMaxSize;

    // Flight animation state
    SP<Render::IFramebuffer> m_flightFB;
    CBox                     m_flightFrom;
    CBox                     m_flightTo;
    double                   m_flightT        = 0.0;
    double                   m_flightDuration = 0.24;
    bool                     m_hasTargetHide  = false;
    bool                     m_foldForceTile  = false;
    CBox                     m_targetHideBox;

    // Demo animation
    bool                     m_inDemo         = false;
    std::string              m_demoKind;
    double                   m_demoT          = 0.0;
    double                   m_demoDuration   = 0.6;

    // Chameleon surface luminance probe
    SSurfaceProbeResult      m_probe;
    bool                     m_probeDirty     = true;
};

extern std::vector<CUniversalOSGrip*>        g_grips;
extern CStratumControlRenderer               g_stratumRenderer;
extern CLiquidGlassRenderer                  g_liquidGlassRenderer;
extern CSurfaceProber                        g_surfaceProber;
extern double                                g_slowmo;
extern std::function<void(CUniversalOSGrip*)> g_onGripDestroyed;

void              postGripEvent(const std::string& data);
CUniversalOSGrip* findGripByWindow(PHLWINDOW w);
CUniversalOSGrip* findGripByAddress(const std::string& addr);
std::string       formatAddressHex(PHLWINDOW w);
