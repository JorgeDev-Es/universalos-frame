#include "UniversalOSGrip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/ipc/s2/S2.hpp>
#include <hyprland/src/layout/LayoutManager.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/Pass.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>

std::vector<CUniversalOSGrip*>         g_grips;
CStratumControlRenderer                g_stratumRenderer;
CLiquidGlassRenderer                   g_liquidGlassRenderer;
CSurfaceProber                         g_surfaceProber;
double                                 g_slowmo = 1.0;
std::function<void(CUniversalOSGrip*)> g_onGripDestroyed;

namespace {

constexpr double kRestPillH      = 5.5;
constexpr double kHoverPillH     = 8.0;
constexpr double kMenuWidth      = 126.0;
constexpr double kMenuHeight     = 36.0;
constexpr double kHideZoneMargin = 56.0;
constexpr double kSideZoneX      = 48.0;
constexpr double kMinTopZoneH    = 38.0;

const char* zoneName(EGripZone z) {
    switch (z) {
        case EGripZone::Top:   return "top";
        case EGripZone::Hide:  return "hide";
        case EGripZone::Left:  return "left";
        case EGripZone::Right: return "right";
        default:               return "none";
    }
}

float approach(float cur, float target, float rate, double dt) {
    const float k = static_cast<float>(1.0 - std::exp(-static_cast<double>(rate) * std::clamp(dt, 0.0, 0.05)));
    const float next = cur + (target - cur) * k;
    return (std::abs(target - next) < 0.002f) ? target : next;
}

float lerpf(float a, float b, float t) {
    return a + (b - a) * std::clamp(t, 0.0f, 1.0f);
}

double lerpd(double a, double b, double t) {
    return a + (b - a) * std::clamp(t, 0.0, 1.0);
}

CBox boxUnion(const CBox& a, const CBox& b) {
    const double minX = std::min(a.x, b.x);
    const double minY = std::min(a.y, b.y);
    const double maxX = std::max(a.x + a.width, b.x + b.width);
    const double maxY = std::max(a.y + a.height, b.y + b.height);
    return CBox{minX, minY, std::max(0.0, maxX - minX), std::max(0.0, maxY - minY)};
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20)
                    out += std::format("\\u{:04x}", c);
                else
                    out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

PHLMONITOR monitorAtPos(const Vector2D& pos, const PHLMONITOR& fallback) {
    if (State::monitorState()) {
        for (const auto& m : State::monitorState()->monitors()) {
            if (m && m->logicalBox().containsPoint(pos))
                return m;
        }
    }
    return fallback;
}

CBox windowGoalBox(const PHLWINDOW& w) {
    if (!w)
        return {};
    if (auto t = w->layoutTarget()) {
        const CBox tb = t->position();
        if (tb.width > 1.0 && tb.height > 1.0)
            return tb;
    }
    return CBox{w->positionAnimation()->goal(), w->sizeAnimation()->goal()};
}

std::vector<PHLWINDOW> tiledWindowsOnWorkspace(const PHLWORKSPACE& ws) {
    std::vector<PHLWINDOW> out;
    if (!ws || !Desktop::windowState())
        return out;
    for (const auto& w : Desktop::windowState()->windows()) {
        if (!w || !w->mapped() || w->isHidden())
            continue;
        if (w->m_workspace != ws || w->isFloating())
            continue;
        if (ws->addressableName().rfind("special:universalos-", 0) == 0)
            continue;
        out.push_back(w);
    }
    return out;
}

} // namespace

void postGripEvent(const std::string& data) {
    if (IPC::Socket2::sock())
        IPC::Socket2::sock()->postEvent({"universalosgrip", data});
}

std::string formatAddressHex(PHLWINDOW w) {
    if (!w)
        return "0x0";
    return std::format("0x{:x}", reinterpret_cast<uintptr_t>(w.get()));
}

CUniversalOSGrip* findGripByWindow(PHLWINDOW w) {
    if (!w)
        return nullptr;
    for (auto* g : g_grips) {
        if (g && g->window() == w)
            return g;
    }
    return nullptr;
}

CUniversalOSGrip* findGripByAddress(const std::string& addr) {
    if (addr.empty())
        return nullptr;
    std::string clean = addr;
    if (clean.rfind("0x", 0) == 0 || clean.rfind("0X", 0) == 0)
        clean = clean.substr(2);
    char*     end = nullptr;
    uintptr_t ptr = std::strtoull(clean.c_str(), &end, 16);
    if (!end || *end != '\0' || ptr == 0)
        return nullptr;
    for (auto* g : g_grips) {
        if (g && reinterpret_cast<uintptr_t>(g->window().get()) == ptr)
            return g;
    }
    return nullptr;
}

// --- CGripPass ---

CGripPass::CGripPass(CUniversalOSGrip* grip, PHLMONITOR monitor, float alpha)
    : m_grip(grip), m_monitor(std::move(monitor)), m_alpha(alpha) {}

std::optional<CBox> CGripPass::boundingBox(Render::CRenderContext& ctx) {
    if (!m_grip || !m_monitor)
        return std::nullopt;
    if (std::find(g_grips.begin(), g_grips.end(), m_grip) == g_grips.end())
        return std::nullopt;
    if (m_grip->hasZonePreview())
        return std::nullopt;
    CBox b = m_grip->visualPaddedGlobal();
    b.translate(-m_monitor->m_position);
    b.round();
    b.expand(4.0);
    ctx.m_data.renderModif.applyToBox(b);
    return b;
}

std::vector<UP<IPassElement>> CGripPass::draw(Render::CRenderContext& ctx) {
    if (m_grip && std::find(g_grips.begin(), g_grips.end(), m_grip) != g_grips.end())
        m_grip->renderPass(ctx, m_monitor, m_alpha);
    return {};
}

// --- CFlightPass ---

CFlightPass::CFlightPass(CUniversalOSGrip* grip, PHLMONITOR monitor)
    : m_grip(grip), m_monitor(std::move(monitor)) {}

std::vector<UP<IPassElement>> CFlightPass::draw(Render::CRenderContext& ctx) {
    if (m_grip && std::find(g_grips.begin(), g_grips.end(), m_grip) != g_grips.end())
        m_grip->renderFlight(ctx, m_monitor);
    return {};
}

// --- CUniversalOSGrip ---

CUniversalOSGrip::CUniversalOSGrip(PHLWINDOW window) : IHyprWindowDecoration(window), m_win(window) {
    g_grips.push_back(this);
    syncClassCache();
}

CUniversalOSGrip::~CUniversalOSGrip() {
    if (g_onGripDestroyed)
        g_onGripDestroyed(this);
    auto it = std::find(g_grips.begin(), g_grips.end(), this);
    if (it != g_grips.end())
        g_grips.erase(it);
}

SDecorationPositioningInfo CUniversalOSGrip::getPositioningInfo() {
    SDecorationPositioningInfo info;
    info.policy         = DECORATION_POSITION_ABSOLUTE;
    info.priority       = 10;
    info.reserved       = false;
    info.desiredExtents = {{0.0, 0.0}, {0.0, 0.0}};
    return info;
}

void CUniversalOSGrip::updateWindow(PHLWINDOW window) {
    m_win = window;
    syncClassCache();
    if (!m_probe.valid)
        m_probeDirty = true;
}

void CUniversalOSGrip::syncClassCache() {
    auto w = m_win.lock();
    if (!w)
        return;
    m_cachedClass = w->metadata().appID();
    m_cachedTitle = w->metadata().title();
}

std::string CUniversalOSGrip::addressHex() const {
    return formatAddressHex(m_win.lock());
}

PHLMONITOR CUniversalOSGrip::monitor() const {
    auto w = m_win.lock();
    if (!w)
        return nullptr;
    if (auto m = w->m_monitor.lock())
        return m;
    return Desktop::focusState()->monitor();
}

CBox CUniversalOSGrip::windowGlobal() const {
    auto w = m_win.lock();
    if (!w)
        return {};
    const Vector2D pos  = w->positionAnimation()->value();
    const Vector2D size = w->sizeAnimation()->value();
    return CBox{pos, size};
}

CBox CUniversalOSGrip::menuBoxGlobal() const {
    const CBox   wb = windowGlobal();
    const double mw = std::min(kMenuWidth, std::max(106.0, wb.width - 10.0));
    double       x  = wb.x + (wb.width - mw) * 0.5;
    double       y  = wb.y + 4.0;
    if (auto m = monitor()) {
        const CBox mb = m->logicalBox();
        x = std::clamp(x, mb.x + 6.0, mb.x + std::max(6.0, mb.width - mw - 6.0));
        y = std::clamp(y, mb.y + 2.0, mb.y + std::max(2.0, mb.height - kMenuHeight - 6.0));
    }
    return CBox{x, y, mw, kMenuHeight};
}

CBox CUniversalOSGrip::pillBoxGlobal() const {
    const CBox   wb        = windowGlobal();
    const double restW     = std::clamp(wb.width * 0.14, 44.0, 108.0);
    const double hoverW    = restW + 10.0;
    const double lineW     = lerpd(restW, hoverW, m_hoverT);
    const double lineH     = lerpd(kRestPillH, kHoverPillH, m_hoverT);
    const double lineY     = wb.y + lerpd(7.0, 6.0, m_hoverT);
    const double lineX     = wb.x + (wb.width - lineW) * 0.5;

    if (m_expandT <= 0.001f)
        return CBox{lineX, lineY, lineW, lineH};

    const CBox menu = menuBoxGlobal();
    // Smooth eased interpolation for buttery Liquid Glass morphing
    const double t = m_expandT;
    return CBox{
        lerpd(lineX, menu.x, t),
        lerpd(lineY, menu.y, t),
        lerpd(lineW, menu.width, t),
        lerpd(lineH, menu.height, t),
    };
}

CBox CUniversalOSGrip::visualPaddedGlobal() const {
    const CBox   box  = pillBoxGlobal();
    const double padX = lerpf(10.0f, 24.0f, m_expandT);
    const double padT = lerpf(7.0f, 16.0f, m_expandT);
    const double padB = lerpf(11.0f, 28.0f, m_expandT);
    return CBox{box.x - padX, box.y - padT, box.width + padX * 2.0, box.height + padT + padB};
}

CBox CUniversalOSGrip::hitBandGlobal() const {
    const CBox   wb    = windowGlobal();
    const double pillW = std::clamp(wb.width * 0.14, 44.0, 108.0);
    return CBox{wb.x + (wb.width - pillW) * 0.5 - 16.0, wb.y, pillW + 32.0, 24.0};
}

bool CUniversalOSGrip::isInHiddenWorkspace() const {
    if (m_heldKind == EHeldKind::Hidden)
        return true;
    auto w = m_win.lock();
    return w && w->m_workspace && w->m_workspace->addressableName() == "special:universalos-hidden";
}

bool CUniversalOSGrip::isHiddenSpecialVisible() const {
    auto w = m_win.lock();
    if (!w || w->isHidden())
        return false;
    auto ws = w->m_workspace;
    if (!ws || ws->addressableName() != "special:universalos-hidden")
        return false;
    auto m = monitor();
    return m && m->m_activeSpecialWorkspace == ws;
}

bool CUniversalOSGrip::isOnVisibleWorkspace() const {
    auto w = m_win.lock();
    if (!w || w->isHidden())
        return false;
    auto ws = w->m_workspace;
    if (!ws)
        return false;
    auto m = monitor();
    if (!m)
        return false;
    if (ws->addressableName() == "special:universalos-hidden")
        return m->m_activeSpecialWorkspace == ws;
    if (ws->addressableName().rfind("special:universalos-", 0) == 0)
        return false;
    return m->m_activeWorkspace == ws || m->m_activeSpecialWorkspace == ws;
}

bool CUniversalOSGrip::shown() const {
    auto w = m_win.lock();
    if (!w || w->isHidden())
        return false;
    if (m_heldKind != EHeldKind::None && !isHiddenSpecialVisible())
        return false;
    if (!isOnVisibleWorkspace())
        return false;
    if (Fullscreen::controller()->isFullscreen(w, Fullscreen::FSMODE_FULLSCREEN))
        return false;
    return true;
}

bool CUniversalOSGrip::barActive() const {
    return shown() && (m_hovered || m_menuOpen || m_pressed || m_state == EGripState::Dragging);
}

bool CUniversalOSGrip::canHit() const {
    return shown();
}

bool CUniversalOSGrip::inMenuBox(const Vector2D& pos) const {
    if (!canHit())
        return false;
    CBox mb = menuBoxGlobal();
    mb.expand(4.0);
    return pos.x >= mb.x && pos.x <= mb.x + mb.width &&
           pos.y >= mb.y && pos.y <= mb.y + mb.height;
}

bool CUniversalOSGrip::inTopBand(const Vector2D& pos) const {
    if (!canHit())
        return false;
    if (m_menuOpen && inMenuBox(pos))
        return true;
    const CBox hit = hitBandGlobal();
    return pos.x >= hit.x && pos.x <= hit.x + hit.width &&
           pos.y >= hit.y && pos.y <= hit.y + hit.height;
}

int CUniversalOSGrip::hitMenuButton(const Vector2D& pos) const {
    if (!canHit() || !m_menuOpen)
        return -1;
    const CBox mb = menuBoxGlobal();
    if (pos.x < mb.x || pos.x > mb.x + mb.width || pos.y < mb.y || pos.y > mb.y + mb.height)
        return -1;
    const double rel = (pos.x - mb.x) / std::max(1.0, mb.width);
    if (rel < (1.0 / 3.0))
        return 0; // Minimize (hidden)
    if (rel < (2.0 / 3.0))
        return 1; // Maximize (toggle)
    return 2;     // Close
}

void CUniversalOSGrip::damagePill() {
    auto m = monitor();
    if (!m || !g_pHyprRenderer)
        return;
    const CBox cur = visualPaddedGlobal();
    CBox       dmg = m_hasLastVisualBox ? boxUnion(m_lastVisualBox, cur) : cur;
    dmg.expand(6.0);
    g_pHyprRenderer->damageBox(dmg);
}

void CUniversalOSGrip::damageSplitPreview() {
    auto m = monitor();
    if (!m || !g_pHyprRenderer)
        return;
    g_pHyprRenderer->damageBox(m->logicalBox());
}

void CUniversalOSGrip::damageEntire() {
    auto w = m_win.lock();
    if (!w || !g_pHyprRenderer)
        return;
    g_pHyprRenderer->damageWindow(w);
    damagePill();
}

void CUniversalOSGrip::updateHover(const Vector2D& pos) {
    const bool inside = inTopBand(pos);
    const int  btn    = m_menuOpen ? hitMenuButton(pos) : -1;

    if (inside != m_hovered || btn != m_hoverBtn) {
        m_hovered  = inside;
        m_hoverBtn = btn;
        damagePill();
    }

    if (inside && !m_hoverSent) {
        m_hoverSent = true;
        postGripEvent("hover," + addressHex());
    } else if (!inside) {
        m_hoverSent = false;
    }
}

void CUniversalOSGrip::clearHover() {
    if (m_hovered || m_hoverBtn != -1 || m_pressedBtn != -1 || m_pressed) {
        m_hovered    = false;
        m_hoverBtn   = -1;
        m_pressedBtn = -1;
        m_pressed    = false;
        m_hoverSent  = false;
        damagePill();
    }
}

void CUniversalOSGrip::setPressed(bool down, const Vector2D& pos) {
    m_pressed = down;
    if (down) {
        const CBox b = pillBoxGlobal();
        m_pressOffset = pos - Vector2D{b.x + b.width * 0.5, b.y + b.height * 0.5};
    }
    damagePill();
}

void CUniversalOSGrip::setPressedMenuBtn(int idx) {
    m_pressedBtn = idx;
    if (idx >= 0) {
        const CBox   mb    = menuBoxGlobal();
        const double slotW = mb.width / 3.0;
        m_pressOffset = Vector2D{(idx - 1) * slotW, 0.0};
    }
    damagePill();
}

void CUniversalOSGrip::openMenu() {
    if (m_menuOpen || m_state == EGripState::Dragging || m_state == EGripState::Folding)
        return;
    m_menuOpen   = true;
    m_pressed    = false;
    m_hoverBtn   = -1;
    m_pressedBtn = -1;
    postGripEvent("menuopen," + addressHex());
    damagePill();
}

void CUniversalOSGrip::closeMenu() {
    if (!m_menuOpen)
        return;
    m_menuOpen   = false;
    m_hoverBtn   = -1;
    m_pressedBtn = -1;
    postGripEvent("menuclose," + addressHex());
    damagePill();
}

void CUniversalOSGrip::toggleMenu() {
    if (m_menuOpen)
        closeMenu();
    else
        openMenu();
}

void CUniversalOSGrip::activateMenuButton(int idx) {
    auto w = window();
    const bool inHidden = isInHiddenWorkspace();
    closeMenu();
    if (!w)
        return;
    if (idx == 0) {
        if (inHidden) {
            restore(w, true);
        } else {
            takeHome(w);
            fold(w, EGripZone::Hide);
        }
    } else if (idx == 1) {
        fill(w);
    } else if (idx == 2) {
        closeWin(w);
    }
}

void CUniversalOSGrip::doubleClick(PHLWINDOW window) {
    if (!window)
        return;
    closeMenu();

    const bool isMax = Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED);
    if (isInHiddenWorkspace()) {
        // Hidden workspace vice-versa: double-clicking a maximized frame restores it to the workspace
        if (isMax)
            restore(window, true);
        else
            fill(window);
        return;
    }

    // Sole tiled window already fills the workspace -> do nothing (neither maximize nor unmaximize)
    if (!window->isFloating() && countOtherTiledWindows(window->m_workspace) == 0)
        return;

    // Toggle maximize (same as Super + D): maximizes or unmaximizes without hiding
    fill(window);
}

SStratumPalette CUniversalOSGrip::effectivePalette() const {
    SStratumPalette pal;
    pal.isLight = m_probe.valid ? m_probe.isLight : false;
    return pal;
}

void CUniversalOSGrip::closeHiddenOverlayIfEmpty(PHLMONITOR m, PHLWORKSPACE hiddenWs, PHLWINDOW excluding) {
    if (!m || !hiddenWs || hiddenWs->addressableName() != "special:universalos-hidden")
        return;
    if (m->m_activeSpecialWorkspace != hiddenWs)
        return;
    bool hasOther = false;
    if (Desktop::windowState()) {
        for (const auto& ow : Desktop::windowState()->windows()) {
            if (!ow || ow == excluding || !ow->mapped() || ow->isHidden())
                continue;
            if (ow->m_workspace == hiddenWs) {
                hasOther = true;
                break;
            }
        }
    }
    if (!hasOther)
        (void)Config::Actions::toggleSpecial(hiddenWs);
}

int CUniversalOSGrip::countOtherTiledWindows(PHLWORKSPACE ws) const {
    auto self = m_win.lock();
    int  n    = 0;
    for (const auto& w : tiledWindowsOnWorkspace(ws)) {
        if (w != self)
            ++n;
    }
    return n;
}

CBox CUniversalOSGrip::zonePreviewBox(PHLMONITOR m, EGripZone z) const {
    if (!m || z == EGripZone::None)
        return {};
    const CBox mb   = m->logicalBox();
    const CBox work = m->logicalBoxMinusReserved();
    if (z == EGripZone::Hide) {
        constexpr double pw = 176.0;
        constexpr double ph = 14.0;
        return CBox{mb.x + (mb.width - pw) * 0.5, mb.y + mb.height - 24.0, pw, ph};
    }
    if (z == EGripZone::Top) {
        return CBox{work.x + 8.0, work.y + 8.0, std::max(1.0, work.width - 16.0), std::max(1.0, work.height - 16.0)};
    }
    // Left / Right tile preview: full workArea if this would be the sole tiled window
    const bool solo = (countOtherTiledWindows(m->m_activeWorkspace) == 0);
    if (solo) {
        return CBox{work.x + 8.0, work.y + 8.0, std::max(1.0, work.width - 16.0), std::max(1.0, work.height - 16.0)};
    }
    return CBox{
        work.x + (z == EGripZone::Right ? work.width * 0.5 + 4.0 : 8.0),
        work.y + 8.0,
        std::max(1.0, work.width * 0.5 - 12.0),
        std::max(1.0, work.height - 16.0),
    };
}

void CUniversalOSGrip::draw(Render::CRenderContext& ctx, PHLMONITOR monitor, float const& a,
                            const Render::SWindowRenderPresentation& presentation) {
    if (!monitor || !g_pHyprRenderer)
        return;

    if (m_state == EGripState::Folding && m_flightFB) {
        g_pHyprRenderer->addPassElement(ctx, makeUnique<CFlightPass>(this, monitor));
        return;
    }

    if (!shown())
        return;

    g_pHyprRenderer->addPassElement(ctx, makeUnique<CGripPass>(this, monitor, a));
}

void CUniversalOSGrip::renderPass(Render::CRenderContext& ctx, PHLMONITOR monitor, float alpha) {
    if (!shown() || !monitor || !Render::GL::g_pHyprOpenGL)
        return;

    auto w = m_win.lock();
    if (w && m_probeDirty) {
        auto res = g_surfaceProber.step(w);
        if (res.valid) {
            m_probe      = res;
            m_probeDirty = false;
        }
    }

    const bool isLight = m_probe.valid ? m_probe.isLight : false;

    // 1. Liquid Glass drop-zone preview overlay while dragging toward an edge
    const EGripZone previewZone = (m_zone != EGripZone::None) ? m_zone : m_lastZone;
    if (m_zoneT > 0.01f && previewZone != EGripZone::None &&
        monitor == monitorAtPos(m_dragCurPos, monitor)) {
        const CBox  pbox     = zonePreviewBox(monitor, previewZone);
        const bool  inHidden = isInHiddenWorkspace();
        const bool  isHide   = (previewZone == EGripZone::Hide) && !inHidden;
        const bool  isTop    = (previewZone == EGripZone::Top) || (previewZone == EGripZone::Hide && inHidden);
        const float pr       = (previewZone == EGripZone::Hide) ? 7.0f : 18.0f;
        const auto  pstyle   = CLiquidGlassRenderer::zonePreviewStyle(pbox, pr, isLight, isHide, isTop, m_zoneT * 0.92f);
        g_liquidGlassRenderer.draw(ctx, monitor, pstyle);
    }

    const float frameAlpha = std::clamp(alpha * (barActive() ? 1.0f : 0.92f), 0.f, 1.f);
    if (frameAlpha <= 0.005f)
        return;

    // 2. Centered top-edge Liquid Glass frame pill (morphs smoothly into rounded menu on right-click)
    const CBox  box    = pillBoxGlobal();
    const float radius = static_cast<float>(box.height * 0.5);
    const auto  style  = CLiquidGlassRenderer::frameStyle(
        box, radius, isLight,
        m_probe.valid, m_probe.r, m_probe.g, m_probe.b,
        m_hoverT, m_expandT, m_pressT, m_pressOffset, frameAlpha);
    g_liquidGlassRenderer.draw(ctx, monitor, style);

    m_lastVisualBox    = style.paddedLogicalBox();
    m_hasLastVisualBox = true;

    // 3. Expanded menu classic window controls: Minimize (hide), Maximize, Close
    if (m_expandT > 0.14f) {
        const float iconA = std::clamp((m_expandT - 0.14f) / 0.72f, 0.0f, 1.0f) * frameAlpha;
        if (iconA > 0.005f) {
            const double padX = 6.0;
            const double padY = 4.0;
            const CBox   glyphBox{
                box.x + padX,
                box.y + padY,
                std::max(1.0, box.width - padX * 2.0),
                std::max(1.0, box.height - padY * 2.0),
            };
            const bool  isMax      = w && Fullscreen::controller()->isFullscreen(w, Fullscreen::FSMODE_MAXIMIZED);
            const bool  inHidden   = isInHiddenWorkspace();
            const float glyphScale = lerpf(0.62f, 1.0f, iconA);
            g_stratumRenderer.draw(ctx, monitor, glyphBox, iconA, glyphScale, effectivePalette(),
                                   m_btnHoverT[0], m_btnHoverT[1], m_btnHoverT[2],
                                   m_btnPressT[0], m_btnPressT[1], m_btnPressT[2],
                                   isMax, inHidden);
        }
    }
}

void CUniversalOSGrip::renderFlight(Render::CRenderContext& ctx, PHLMONITOR monitor) {
    if (!m_flightFB || !monitor || !Render::GL::g_pHyprOpenGL)
        return;

    auto tex = m_flightFB->getTexture();
    if (!tex)
        return;

    const double t     = std::clamp(m_flightT / std::max(0.01, m_flightDuration), 0.0, 1.0);
    const double ease  = 1.0 - std::pow(1.0 - t, 3.0);
    const double curX  = m_flightFrom.x + (m_flightTo.x - m_flightFrom.x) * ease;
    const double curY  = m_flightFrom.y + (m_flightTo.y - m_flightFrom.y) * ease;
    const double curW  = m_flightFrom.width + (m_flightTo.width - m_flightFrom.width) * ease;
    const double curH  = m_flightFrom.height + (m_flightTo.height - m_flightFrom.height) * ease;
    const float  alpha = static_cast<float>(std::clamp(1.0 - ease * 0.85, 0.0, 1.0));

    CBox box{curX, curY, std::max(1.0, curW), std::max(1.0, curH)};
    box.translate(-monitor->m_position);
    box.scale(monitor->m_scale);
    box.round();

    Render::GL::CHyprOpenGLImpl::STextureRenderData tdata;
    tdata.a     = alpha;
    tdata.round = 14;
    Render::GL::g_pHyprOpenGL->renderTexture(ctx, tex, box, tdata);
}

EGripZone CUniversalOSGrip::zoneForPos(const Vector2D& pos) const {
    auto m = monitorAtPos(pos, monitor());
    if (!m)
        return EGripZone::None;
    const CBox   mb       = m->logicalBox();
    const CBox   work     = m->logicalBoxMinusReserved();
    const double topZoneY = (work.y > mb.y + 4.0) ? work.y : (mb.y + kMinTopZoneH);

    if (pos.y >= mb.y + mb.height - kHideZoneMargin)
        return EGripZone::Hide;
    if (pos.y <= topZoneY)
        return EGripZone::Top;
    if (pos.x <= mb.x + kSideZoneX)
        return EGripZone::Left;
    if (pos.x >= mb.x + mb.width - kSideZoneX)
        return EGripZone::Right;
    return EGripZone::None;
}

void CUniversalOSGrip::dragStart(PHLWINDOW window, const Vector2D& pos, bool superHeld) {
    if (!window)
        return;

    closeMenu();
    m_state            = EGripState::Dragging;
    m_zone             = EGripZone::None;
    m_lastZone         = EGripZone::None;
    m_dragStartPos     = pos;
    m_dragCurPos       = pos;
    const CBox wb      = windowGlobal();
    m_winStartPos      = wb.pos();
    m_winStartSize     = wb.size();
    m_dragWasFloating  = window->isFloating();
    m_dragWasMaximized = Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED);
    m_lastSwapTarget.reset();
    m_velocitySamples.clear();
    m_velocitySamples.emplace_back(pos, std::chrono::steady_clock::now());

    const auto m    = monitorAtPos(pos, monitor());
    const CBox work = m ? m->logicalBoxMinusReserved() : wb;

    Vector2D targetSize = wb.size();
    Vector2D targetPos  = wb.pos();

    if (m_dragWasMaximized) {
        Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);
        if (m_hasSavedPreMax) {
            targetSize = Vector2D{
                std::clamp(m_savedPreMaxSize.x, 360.0, std::max(360.0, work.width - 32.0)),
                std::clamp(m_savedPreMaxSize.y, 240.0, std::max(240.0, work.height - 32.0)),
            };
        } else {
            targetSize = Vector2D{
                std::max(420.0, work.width * 0.72),
                std::max(300.0, work.height * 0.72),
            };
        }
        targetPos = Vector2D{
            std::clamp(pos.x - targetSize.x * 0.5, work.x + 8.0, work.x + std::max(8.0, work.width - targetSize.x - 8.0)),
            std::max(work.y + 2.0, pos.y - 10.0),
        };
    } else if (!m_dragWasFloating) {
        const bool fillsWorkspace = wb.width >= work.width * 0.94 && wb.height >= work.height * 0.94;
        if (fillsWorkspace) {
            targetSize = Vector2D{
                std::max(420.0, work.width * 0.78),
                std::max(300.0, work.height * 0.78),
            };
            targetPos = Vector2D{
                std::clamp(pos.x - targetSize.x * 0.5, work.x + 8.0, work.x + std::max(8.0, work.width - targetSize.x - 8.0)),
                std::max(work.y + 2.0, pos.y - 10.0),
            };
        }
    }

    m_superSavedFloatSize = targetSize;
    m_dragSize            = targetSize;
    m_grabOffset          = pos - targetPos;

    if (superHeld) {
        // Start directly in live tile-reposition mode
        m_superTileMode = true;
        if (window->isFloating())
            (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);
        if (g_layoutManager && m)
            g_layoutManager->recalculateMonitor(m);
        followLayout(window);
        repositionTileAt(window, pos);
    } else {
        m_superTileMode = false;
        placeAt(window, targetPos, targetSize);
    }

    postGripEvent("lift," + addressHex());
    damagePill();
}

void CUniversalOSGrip::repositionTileAt(PHLWINDOW window, const Vector2D& pos) {
    if (!window)
        return;

    auto       curMon   = monitorAtPos(pos, monitor());
    const bool inHidden = isInHiddenWorkspace();

    // Move across monitors while staying tiled (unless inside special:universalos-hidden)
    if (!inHidden && curMon && curMon->m_activeWorkspace && window->m_workspace != curMon->m_activeWorkspace) {
        (void)Config::Actions::moveToWorkspace(curMon->m_activeWorkspace, false, window);
        m_lastSwapTarget.reset();
        if (g_layoutManager)
            g_layoutManager->recalculateMonitor(curMon);
        followLayout(window);
    }

    auto ws = window->m_workspace;
    if (!ws)
        return;

    // Already inside our own tile slot -> do nothing
    if (windowGoalBox(window).containsPoint(pos)) {
        if (auto prev = m_lastSwapTarget.lock(); prev && std::hypot(pos.x - m_lastSwapPos.x, pos.y - m_lastSwapPos.y) > 28.0)
            m_lastSwapTarget.reset();
        return;
    }

    PHLWINDOW hit = nullptr;
    for (const auto& other : tiledWindowsOnWorkspace(ws)) {
        if (other == window)
            continue;
        if (windowGoalBox(other).containsPoint(pos)) {
            hit = other;
            break;
        }
    }
    if (!hit)
        return;

    // Prevent ping-pong swaps on asymmetric split ratios until pointer moves noticeably
    if (auto prev = m_lastSwapTarget.lock(); prev == hit && std::hypot(pos.x - m_lastSwapPos.x, pos.y - m_lastSwapPos.y) < 32.0)
        return;

    m_lastSwapTarget = hit;
    m_lastSwapPos    = pos;
    (void)Config::Actions::swapWith(hit, window);
    if (g_layoutManager && curMon)
        g_layoutManager->recalculateMonitor(curMon);
    followLayout(window);
}

void CUniversalOSGrip::setSuperDrag(bool superHeld, const Vector2D& pos) {
    if (m_state != EGripState::Dragging || m_superTileMode == superHeld)
        return;

    auto w = m_win.lock();
    if (!w)
        return;

    m_dragCurPos = pos;
    m_lastSwapTarget.reset();

    auto       m    = monitorAtPos(pos, monitor());
    const CBox work = m ? m->logicalBoxMinusReserved() : windowGlobal();

    if (superHeld) {
        // Switch drag repositioning to live tiled mode
        m_superTileMode       = true;
        m_superSavedFloatSize = m_dragSize;
        if (m_zone != EGripZone::None) {
            m_zone = EGripZone::None;
            postGripEvent(std::format("zone,{},none", addressHex()));
            damageSplitPreview();
        }
        if (Fullscreen::controller()->isFullscreen(w, Fullscreen::FSMODE_MAXIMIZED))
            Fullscreen::controller()->setFullscreenMode(w, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);
        if (w->isFloating())
            (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, w);
        if (g_layoutManager && m)
            g_layoutManager->recalculateMonitor(m);
        followLayout(w);
        repositionTileAt(w, pos);
    } else {
        // Released Super -> switch back to floating drag anchored under the pointer
        m_superTileMode = false;
        Vector2D floatSize = m_superSavedFloatSize;
        if (floatSize.x < 100.0 || floatSize.y < 100.0) {
            floatSize = Vector2D{
                std::max(420.0, work.width * 0.78),
                std::max(300.0, work.height * 0.78),
            };
        }
        const Vector2D floatPos{
            std::clamp(pos.x - floatSize.x * 0.5, work.x + 8.0, work.x + std::max(8.0, work.width - floatSize.x - 8.0)),
            std::max(work.y + 2.0, pos.y - 10.0),
        };
        m_dragSize   = floatSize;
        m_grabOffset = pos - floatPos;
        placeAt(w, floatPos, floatSize);
        const EGripZone nextZone = zoneForPos(pos);
        if (nextZone != m_zone) {
            m_zone = nextZone;
            if (m_zone != EGripZone::None)
                m_lastZone = m_zone;
            postGripEvent(std::format("zone,{},{}", addressHex(), zoneName(m_zone)));
            damageSplitPreview();
        }
    }
    damagePill();
    damageEntire();
}

void CUniversalOSGrip::onMove(const Vector2D& pos) {
    if (m_state != EGripState::Dragging) {
        updateHover(pos);
        return;
    }

    m_dragCurPos = pos;
    auto now     = std::chrono::steady_clock::now();
    m_velocitySamples.emplace_back(pos, now);
    while (m_velocitySamples.size() > 6)
        m_velocitySamples.pop_front();

    if (m_superTileMode) {
        if (auto w = m_win.lock())
            repositionTileAt(w, pos);
        damagePill();
        return;
    }

    if (auto w = m_win.lock()) {
        placeAt(w, pos - m_grabOffset, m_dragSize);
    }

    const EGripZone nextZone = zoneForPos(pos);
    if (nextZone != m_zone) {
        m_zone = nextZone;
        if (m_zone != EGripZone::None)
            m_lastZone = m_zone;
        postGripEvent(std::format("zone,{},{}", addressHex(), zoneName(m_zone)));
        damageSplitPreview();
    }
    damagePill();
}

void CUniversalOSGrip::dragEnd(PHLWINDOW window, const Vector2D& pos) {
    if (m_state != EGripState::Dragging)
        return;

    m_dragCurPos = pos;
    const bool wasSuperTile = m_superTileMode;
    m_superTileMode         = false;
    m_lastSwapTarget.reset();

    if (wasSuperTile) {
        postGripEvent("drop," + addressHex());
        m_zone  = EGripZone::None;
        m_state = EGripState::Idle;
        if (window && window->isFloating())
            (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);
        if (auto m = monitorAtPos(pos, monitor()); g_layoutManager && m)
            g_layoutManager->recalculateMonitor(m);
        followLayout(window);
        damageSplitPreview();
        damageEntire();
        return;
    }

    EGripZone z = zoneForPos(pos);

    // Check downward flick velocity when no explicit edge zone was hit
    if (z == EGripZone::None && m_velocitySamples.size() >= 2) {
        const auto&  front = m_velocitySamples.front();
        const auto&  back  = m_velocitySamples.back();
        const double dt    = std::chrono::duration<double>(back.second - front.second).count();
        if (dt > 0.005) {
            const double vy = (back.first.y - front.first.y) / dt;
            if (vy > 950.0)
                z = EGripZone::Hide;
        }
    }

    postGripEvent("drop," + addressHex());
    auto       dropMon  = monitorAtPos(pos, monitor());
    const bool inHidden = isInHiddenWorkspace();
    m_zone = EGripZone::None;

    if (z == EGripZone::Hide) {
        if (inHidden) {
            m_state = EGripState::Idle;
            restore(window, true, true);
        } else {
            m_foldForceTile = true;
            takeHome(window);
            fold(window, z);
        }
    } else if (z == EGripZone::Top) {
        m_state = EGripState::Idle;
        tile(window, dropMon, !m_dragWasMaximized);
    } else if (z == EGripZone::Left || z == EGripZone::Right) {
        side(window, z == EGripZone::Left, dropMon);
        m_state = EGripState::Idle;
    } else {
        // Stay floating ("modo ventana") when released away from screen edges; keep hidden windows in hidden
        if (!inHidden && dropMon && dropMon->m_activeWorkspace && window && window->m_workspace != dropMon->m_activeWorkspace) {
            const CBox curBox = windowGlobal();
            (void)Config::Actions::moveToWorkspace(dropMon->m_activeWorkspace, false, window);
            placeAt(window, curBox.pos(), curBox.size());
        }
        m_savedPreMaxSize = m_dragSize;
        m_hasSavedPreMax  = true;
        m_state           = EGripState::Idle;
    }

    damageSplitPreview();
    damageEntire();
}

void CUniversalOSGrip::takeHome(PHLWINDOW window) {
    if (!window)
        return;
    const CBox wb   = windowGlobal();
    m_hasSavedSide  = true;
    m_savedPos      = (m_state == EGripState::Dragging) ? m_winStartPos : wb.pos();
    m_savedSize     = (m_state == EGripState::Dragging) ? m_winStartSize : wb.size();
    m_savedFloating = (m_state == EGripState::Dragging) ? m_dragWasFloating : window->isFloating();
}

bool CUniversalOSGrip::sideAllowed(PHLWINDOW window) const {
    if (!window)
        return false;
    const auto minS = window->minSize();
    const auto maxS = window->maxSize();
    if (!minS.has_value() || !maxS.has_value())
        return true;
    if (maxS->x <= 0.0)
        return true;
    return std::abs(maxS->x - minS->x) >= 1.0 || std::abs(maxS->y - minS->y) >= 1.0;
}

void CUniversalOSGrip::placeAt(PHLWINDOW window, const Vector2D& pos, const Vector2D& size) {
    if (!window)
        return;
    if (!window->isFloating())
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_ENABLE, window);
    if (g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(window);
    window->positionAnimation()->setValueAndWarp(pos);
    if (window->sizeAnimation()->goal() != size || window->sizeAnimation()->value() != size) {
        window->sizeAnimation()->setValueAndWarp(size);
        window->sendWindowSize(true);
    }
    if (g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(window);
    damagePill();
}

void CUniversalOSGrip::followLayout(PHLWINDOW window) {
    if (!window)
        return;
    window->sendWindowSize(true);
    if (g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(window);
}

void CUniversalOSGrip::fold(PHLWINDOW window, EGripZone zone) {
    if (!window || zone != EGripZone::Hide)
        return;

    closeMenu();
    syncClassCache();
    m_state          = EGripState::Folding;
    m_foldZone       = zone;
    m_flightT        = 0.0;
    m_flightDuration = 0.22 * g_slowmo;
    m_flightFrom     = windowGlobal();

    if (m_hasTargetHide) {
        m_flightTo = m_targetHideBox;
    } else if (auto m = monitor()) {
        CBox mb    = m->logicalBox();
        m_flightTo = CBox{mb.x + mb.width * 0.5 - 24.0, mb.y + mb.height - 32.0, 48.0, 24.0};
    }

    if (g_pHyprRenderer)
        m_flightFB = g_pHyprRenderer->makeSnapshotFB(window);

    postGripEvent(std::format("fold,{},{}", addressHex(), zoneName(zone)));
    damageEntire();
}

void CUniversalOSGrip::finishFold(PHLWINDOW window) {
    if (!window)
        return;

    const bool forceTile = m_foldForceTile;
    m_foldForceTile      = false;
    m_flightFB.reset();
    m_state    = EGripState::Held;
    m_heldKind = EHeldKind::Hidden;
    (void)Config::Actions::moveToWorkspace("special:universalos-hidden", true, window);
    if (forceTile) {
        if (Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED))
            Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);
        if (window->isFloating())
            (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);
        if (auto m = monitor(); g_layoutManager && m)
            g_layoutManager->recalculateMonitor(m);
        followLayout(window);
    }
    postGripEvent(std::format("hidden,{},{}", addressHex(), m_cachedClass));
    damageEntire();
}

void CUniversalOSGrip::restore(PHLWINDOW window, bool focus, bool forceTile) {
    if (!window)
        return;

    auto m        = monitor();
    auto prevWs   = window->m_workspace;
    auto targetWs = m ? m->m_activeWorkspace : nullptr;

    m_foldForceTile = false;
    m_heldKind      = EHeldKind::None;
    m_state         = EGripState::Idle;
    m_flightFB.reset();

    if (targetWs)
        (void)Config::Actions::moveToWorkspace(targetWs, false, window);

    if (forceTile) {
        if (Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED))
            Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);
        if (window->isFloating())
            (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);
        if (g_layoutManager && m)
            g_layoutManager->recalculateMonitor(m);
        followLayout(window);
    }

    closeHiddenOverlayIfEmpty(m, prevWs, window);

    if (focus)
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK, nullptr, false);

    postGripEvent("restored," + addressHex());
    damageEntire();
}

void CUniversalOSGrip::onMovedToWorkspace(PHLWORKSPACE ws) {
    if (m_heldKind == EHeldKind::None || !ws)
        return;
    if (ws->addressableName().rfind("special:universalos-", 0) == 0)
        return;

    m_heldKind = EHeldKind::None;
    m_state    = EGripState::Idle;
    m_flightFB.reset();
    postGripEvent("restored," + addressHex());
    damageEntire();
}

void CUniversalOSGrip::tile(PHLWINDOW window, PHLMONITOR targetMon, bool maximize) {
    if (!window)
        return;

    auto m      = targetMon ? targetMon : monitor();
    auto prevWs = window->m_workspace;
    if (m && m->m_activeWorkspace && window->m_workspace != m->m_activeWorkspace)
        (void)Config::Actions::moveToWorkspace(m->m_activeWorkspace, false, window);

    closeHiddenOverlayIfEmpty(m, prevWs, window);

    if (!maximize && Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED))
        Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);

    if (window->isFloating())
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);

    if (g_layoutManager && m)
        g_layoutManager->recalculateMonitor(m);

    if (maximize) {
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK, nullptr, false);
        if (!Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED))
            (void)Config::Actions::fullscreenWindow(Fullscreen::FSMODE_MAXIMIZED, true, window);
    }

    followLayout(window);
    postGripEvent("tile," + addressHex());
    damageEntire();
}

void CUniversalOSGrip::side(PHLWINDOW window, bool left, PHLMONITOR targetMon) {
    if (!window || !sideAllowed(window))
        return;

    auto m = targetMon ? targetMon : monitor();
    if (!m)
        return;

    if (!m_hasSavedSide) {
        const CBox wb   = windowGlobal();
        m_savedPos      = (m_state == EGripState::Dragging) ? m_winStartPos : wb.pos();
        m_savedSize     = (m_state == EGripState::Dragging) ? m_winStartSize : wb.size();
        m_savedFloating = (m_state == EGripState::Dragging) ? m_dragWasFloating : window->isFloating();
        m_hasSavedSide  = true;
    }

    auto prevWs = window->m_workspace;
    if (m->m_activeWorkspace && window->m_workspace != m->m_activeWorkspace)
        (void)Config::Actions::moveToWorkspace(m->m_activeWorkspace, false, window);

    closeHiddenOverlayIfEmpty(m, prevWs, window);

    if (Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED))
        Fullscreen::controller()->setFullscreenMode(window, Fullscreen::FSMODE_NONE, Fullscreen::FSMODE_NONE, true);

    // Always place into true tiled mode (even if it fills the workspace as the sole window)
    if (window->isFloating())
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);

    if (g_layoutManager)
        g_layoutManager->recalculateMonitor(m);

    auto ws    = window->m_workspace;
    auto tiled = tiledWindowsOnWorkspace(ws);
    if (tiled.size() >= 2) {
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK, nullptr, false);

        if (tiled.size() == 2) {
            PHLWINDOW other = (tiled[0] == window) ? tiled[1] : tiled[0];
            CBox      wb    = windowGoalBox(window);
            CBox      ob    = windowGoalBox(other);

            // Convert a vertical (top/bottom) split into a horizontal (left/right) split
            if (std::abs(wb.middle().x - ob.middle().x) < 20.0) {
                (void)Config::Actions::layoutMessage("togglesplit");
                if (g_layoutManager)
                    g_layoutManager->recalculateMonitor(m);
                wb = windowGoalBox(window);
                ob = windowGoalBox(other);
            }

            if ((left && wb.middle().x > ob.middle().x) || (!left && wb.middle().x < ob.middle().x))
                (void)Config::Actions::swapWith(other, window);
        } else {
            // 3+ tiled windows: shift toward the requested edge, then ensure extreme slot if needed
            const auto dir = left ? Math::DIRECTION_LEFT : Math::DIRECTION_RIGHT;
            for (int step = 0; step < 2; ++step) {
                const double beforeX = windowGoalBox(window).middle().x;
                (void)Config::Actions::moveInDirection(dir, window);
                if (g_layoutManager)
                    g_layoutManager->recalculateMonitor(m);
                const double afterX = windowGoalBox(window).middle().x;
                if (std::abs(afterX - beforeX) < 4.0)
                    break;
            }

            const CBox wb      = windowGoalBox(window);
            PHLWINDOW  extreme = nullptr;
            double     extX    = wb.middle().x;
            for (const auto& other : tiled) {
                if (other == window)
                    continue;
                const double ox = windowGoalBox(other).middle().x;
                if (left ? (ox < extX - 20.0) : (ox > extX + 20.0)) {
                    extX    = ox;
                    extreme = other;
                }
            }
            if (extreme)
                (void)Config::Actions::swapWith(extreme, window);
        }
    }

    if (g_layoutManager)
        g_layoutManager->recalculateMonitor(m);
    followLayout(window);
    syncClassCache();
    postGripEvent(std::format("side,{},{},{}", addressHex(), left ? "left" : "right", m_cachedClass));
    damageEntire();
}

bool CUniversalOSGrip::unside() {
    if (!m_hasSavedSide)
        return false;
    auto w = m_win.lock();
    if (!w)
        return false;

    if (m_savedFloating)
        placeAt(w, m_savedPos, m_savedSize);
    else if (w->isFloating())
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, w);
    m_hasSavedSide = false;
    followLayout(w);
    return true;
}

void CUniversalOSGrip::fill(PHLWINDOW window) {
    if (!window)
        return;
    if (window->isFloating() && !Fullscreen::controller()->isFullscreen(window, Fullscreen::FSMODE_MAXIMIZED)) {
        m_savedPreMaxSize = windowGlobal().size();
        m_hasSavedPreMax  = true;
    }
    (void)Config::Actions::fullscreenWindow(Fullscreen::FSMODE_MAXIMIZED, true, window);
}

void CUniversalOSGrip::closeWin(PHLWINDOW window) {
    if (!window)
        return;
    (void)Config::Actions::closeWindow(window);
}

void CUniversalOSGrip::setTarget(EGripZone kind, const CBox& box) {
    if (kind == EGripZone::Hide) {
        m_hasTargetHide = true;
        m_targetHideBox = box;
    }
}

void CUniversalOSGrip::tick(double dt) {
    const double safeDt = std::clamp(dt, 0.0, 0.05);

    // Smooth Liquid Glass morphing transitions
    const float prevHover   = m_hoverT;
    const float prevPress   = m_pressT;
    const float prevExpand  = m_expandT;
    const float prevZoneT   = m_zoneT;
    float       prevBtnSum  = 0.f;
    for (int i = 0; i < 3; ++i)
        prevBtnSum += m_btnHoverT[i] + m_btnPressT[i];

    const float targetHover  = (m_hovered || m_menuOpen || m_state == EGripState::Dragging) ? 1.f : 0.f;
    const float targetPress  = (m_pressed || m_pressedBtn >= 0) ? 1.f : 0.f;
    const float targetExpand = m_menuOpen ? 1.f : 0.f;
    const float targetZoneT  = (m_state == EGripState::Dragging && m_zone != EGripZone::None) ? 1.f : 0.f;

    m_hoverT  = approach(m_hoverT, targetHover, 14.f, safeDt);
    m_pressT  = approach(m_pressT, targetPress, 18.f, safeDt);
    m_expandT = approach(m_expandT, targetExpand, m_menuOpen ? 16.f : 20.f, safeDt);
    m_zoneT   = approach(m_zoneT, targetZoneT, m_zone != EGripZone::None ? 14.f : 18.f, safeDt);

    float nextBtnSum = 0.f;
    for (int i = 0; i < 3; ++i) {
        m_btnHoverT[i] = approach(m_btnHoverT[i], (m_menuOpen && m_hoverBtn == i) ? 1.f : 0.f, 18.f, safeDt);
        m_btnPressT[i] = approach(m_btnPressT[i], (m_menuOpen && m_pressedBtn == i) ? 1.f : 0.f, 22.f, safeDt);
        nextBtnSum += m_btnHoverT[i] + m_btnPressT[i];
    }

    if (m_zoneT <= 0.005f && m_zone == EGripZone::None)
        m_lastZone = EGripZone::None;

    const bool pillAnim = (m_hoverT != prevHover) || (m_pressT != prevPress) ||
                          (m_expandT != prevExpand) || (std::abs(nextBtnSum - prevBtnSum) > 0.0001f);
    if (pillAnim)
        damagePill();

    if (m_zoneT != prevZoneT)
        damageSplitPreview();

    if (m_state == EGripState::Folding) {
        m_flightT += safeDt;
        if (m_flightT >= m_flightDuration) {
            if (auto w = m_win.lock())
                finishFold(w);
            else {
                m_state = EGripState::Idle;
                m_flightFB.reset();
            }
        } else if (auto m = monitor(); m && g_pHyprRenderer) {
            g_pHyprRenderer->damageBox(m->logicalBox());
        }
    }

    if (m_inDemo) {
        m_demoT += safeDt;
        if (m_demoT >= m_demoDuration) {
            m_inDemo = false;
            m_zone   = EGripZone::None;
            damageEntire();
        }
    }
}

void CUniversalOSGrip::demo(const std::string& kind, double duration) {
    m_inDemo       = true;
    m_demoKind     = kind;
    m_demoT        = 0.0;
    m_demoDuration = std::max(0.05, duration);
    if (kind == "menu")
        toggleMenu();
    damageEntire();
}

std::string CUniversalOSGrip::heldJson() const {
    if (!isInHiddenWorkspace())
        return "";
    return std::format(R"({{"address":"{}","kind":"hidden","class":"{}","title":"{}"}})",
                       addressHex(), jsonEscape(m_cachedClass), jsonEscape(m_cachedTitle));
}

std::string CUniversalOSGrip::probeJson() const {
    return std::format(R"({{"address":"{}","valid":{},"isLight":{},"luminance":{:.3f},"stratum":"{}"}})",
                       addressHex(), m_probe.valid ? "true" : "false", m_probe.isLight ? "true" : "false",
                       m_probe.luminance, g_stratumRenderer.diag());
}
