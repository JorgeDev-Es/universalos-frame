#include "UniversalOSGrip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <format>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/config/shared/actions/ConfigActions.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/state/MonitorState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/workspace/HLWorkspace.hpp>
#include <hyprland/src/managers/fullscreen/FullscreenController.hpp>
#include <hyprland/src/helpers/Color.hpp>
#include <hyprland/src/ipc/s2/S2.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/OpenGL.hpp>
#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/pass/Pass.hpp>

std::vector<CUniversalOSGrip*> g_grips;
CStratumControlRenderer  g_stratumRenderer;
CSurfaceProber           g_surfaceProber;
double                   g_slowmo = 1.0;

namespace {

constexpr double kTopBandHeight = 32.0;
constexpr double kTrioWidth     = 68.0;
constexpr double kTrioHeight    = 20.0;
constexpr double kTrioOffsetX   = 9.0;
constexpr double kTrioOffsetY   = 6.0;
constexpr double kCloseZoneY    = 44.0;
constexpr double kHideZoneMargin = 56.0;
constexpr double kSideZoneX     = 48.0;

const char* zoneName(EGripZone z) {
    switch (z) {
        case EGripZone::Close: return "close";
        case EGripZone::Hide:  return "hide";
        case EGripZone::Left:  return "left";
        case EGripZone::Right: return "right";
        default:               return "none";
    }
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
    char* end = nullptr;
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
    if (m_grip->state() == EGripState::Dragging &&
        (m_grip->zone() == EGripZone::Left || m_grip->zone() == EGripZone::Right))
        return std::nullopt;
    const CBox   wb    = m_grip->windowGlobal();
    const double pillW = std::clamp(wb.width * 0.14, 36.0, 96.0);
    CBox         b{wb.x + (wb.width - pillW) * 0.5, wb.y + 6.0, pillW, 8.0};
    b.translate(-m_monitor->m_position);
    b.scale(m_monitor->m_scale);
    b.round();
    b.expand(2.0);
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

CBox CUniversalOSGrip::trioGlobal() const {
    const CBox   wb    = windowGlobal();
    const double pillW = std::clamp(wb.width * 0.14, 36.0, 96.0);
    return CBox{wb.x + (wb.width - pillW) * 0.5 - 16.0, wb.y, pillW + 32.0, 22.0};
}

CBox CUniversalOSGrip::ctrlQuadGlobal() const {
    return trioGlobal();
}

bool CUniversalOSGrip::isOnVisibleWorkspace() const {
    auto w = m_win.lock();
    if (!w || w->isHidden())
        return false;
    auto ws = w->m_workspace;
    if (!ws)
        return false;
    if (ws->addressableName().rfind("special:universalos-", 0) == 0)
        return false;
    auto m = monitor();
    if (!m)
        return false;
    return m->m_activeWorkspace == ws || m->m_activeSpecialWorkspace == ws;
}

bool CUniversalOSGrip::shown() const {
    auto w = m_win.lock();
    if (!w || w->isHidden() || m_heldKind != EHeldKind::None)
        return false;
    if (!isOnVisibleWorkspace())
        return false;
    if (Fullscreen::controller()->isFullscreen(w, Fullscreen::FSMODE_FULLSCREEN))
        return false;
    return true;
}

bool CUniversalOSGrip::barActive() const {
    return shown() && (m_hovered || m_state == EGripState::Dragging || m_pressedDisc >= 0);
}

bool CUniversalOSGrip::canHit() const {
    return shown();
}

bool CUniversalOSGrip::inTopBand(const Vector2D& pos) const {
    if (!canHit())
        return false;
    const CBox hit = trioGlobal();
    return pos.x >= hit.x && pos.x <= hit.x + hit.width &&
           pos.y >= hit.y && pos.y <= hit.y + hit.height;
}

int CUniversalOSGrip::hitDisc(const Vector2D&) const {
    return -1;
}

void CUniversalOSGrip::damageTrio() {
    auto m = monitor();
    if (!m || !g_pHyprRenderer)
        return;
    CBox b = trioGlobal();
    b.expand(4.0);
    g_pHyprRenderer->damageBox(b);
}

void CUniversalOSGrip::damageDragLines() {
    damageTrio();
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
    damageTrio();
}

void CUniversalOSGrip::updateHover(const Vector2D& pos) {
    const bool inside = inTopBand(pos);
    const int  disc   = inside ? hitDisc(pos) : -1;

    if (inside != m_hovered || disc != m_hoverDisc) {
        m_hovered   = inside;
        m_hoverDisc = disc;
        damageTrio();
    }

    if (inside && !m_hoverSent) {
        m_hoverSent = true;
        postGripEvent("hover," + addressHex());
    } else if (!inside) {
        m_hoverSent = false;
    }
}

void CUniversalOSGrip::clearHover() {
    if (m_hovered || m_hoverDisc != -1 || m_pressedDisc != -1) {
        m_hovered     = false;
        m_hoverDisc   = -1;
        m_pressedDisc = -1;
        m_hoverSent   = false;
        damageTrio();
    }
}

SStratumPalette CUniversalOSGrip::effectivePalette() const {
    SStratumPalette pal;
    pal.isLight = m_probe.valid ? m_probe.isLight : false;
    return pal;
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

    // Split preview overlay when dragging into left/right zone
    if (m_state == EGripState::Dragging && (m_zone == EGripZone::Left || m_zone == EGripZone::Right) &&
        monitor == monitorAtPos(m_dragCurPos, monitor)) {
        CBox mb = monitor->logicalBoxMinusReserved();
        CBox preview{
            mb.x + (m_zone == EGripZone::Right ? mb.width * 0.5 : 8.0),
            mb.y + 8.0,
            mb.width * 0.5 - 16.0,
            mb.height - 16.0,
        };
        preview.translate(-monitor->m_position);
        preview.scale(monitor->m_scale);
        preview.round();

        Render::GL::CHyprOpenGLImpl::SRectRenderData rdata;
        rdata.round = 12;
        Render::GL::g_pHyprOpenGL->renderRect(ctx, preview, CHyprColor{0.55f, 0.72f, 0.98f, 0.16f}, rdata);
    }

    const float frameAlpha = std::clamp(alpha * (barActive() ? 1.0f : 0.72f), 0.f, 1.f);
    if (frameAlpha <= 0.005f)
        return;

    // Centered top-edge integrated grip pill (no external bar, no corner buttons)
    {
        const CBox   wb    = windowGlobal();
        const double pillW = std::clamp(wb.width * 0.14, 36.0, 96.0);
        const double pillH = 3.5;
        CBox pill{
            wb.x + (wb.width - pillW) * 0.5,
            wb.y + 8.0,
            pillW,
            pillH,
        };
        pill.translate(-monitor->m_position);
        pill.scale(monitor->m_scale);
        pill.round();
        ctx.m_data.renderModif.applyToBox(pill);

        const float pillA = frameAlpha * (barActive() ? 0.68f : 0.30f);
        const CHyprColor pillCol = effectivePalette().isLight
                                       ? CHyprColor{0.12f, 0.12f, 0.14f, pillA}
                                       : CHyprColor{0.90f, 0.91f, 0.94f, pillA};
        Render::GL::CHyprOpenGLImpl::SRectRenderData pdata;
        pdata.round = 2;
        Render::GL::g_pHyprOpenGL->renderRect(ctx, pill, pillCol, pdata);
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
    tdata.a = alpha;
    tdata.round = 10;
    Render::GL::g_pHyprOpenGL->renderTexture(ctx, tex, box, tdata);
}

EGripZone CUniversalOSGrip::zoneForPos(const Vector2D& pos) const {
    auto m = monitorAtPos(pos, monitor());
    if (!m)
        return EGripZone::None;
    const CBox mb = m->logicalBox();
    if (pos.y <= mb.y + kCloseZoneY)
        return EGripZone::Close;
    if (pos.y >= mb.y + mb.height - kHideZoneMargin)
        return EGripZone::Hide;
    if (pos.x <= mb.x + kSideZoneX)
        return EGripZone::Left;
    if (pos.x >= mb.x + mb.width - kSideZoneX)
        return EGripZone::Right;
    return EGripZone::None;
}

void CUniversalOSGrip::dragStart(PHLWINDOW window, const Vector2D& pos) {
    if (!window)
        return;
    m_state           = EGripState::Dragging;
    m_zone            = EGripZone::None;
    m_dragStartPos    = pos;
    m_dragCurPos      = pos;
    CBox wb           = windowGlobal();
    m_winStartPos     = wb.pos();
    m_winStartSize    = wb.size();
    m_dragWasFloating = window->isFloating();
    m_velocitySamples.clear();
    m_velocitySamples.emplace_back(pos, std::chrono::steady_clock::now());

    postGripEvent("lift," + addressHex());
    damageTrio();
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

    if (auto w = m_win.lock()) {
        const Vector2D delta = pos - m_dragStartPos;
        placeAt(w, m_winStartPos + delta, m_winStartSize);
    }

    const EGripZone nextZone = zoneForPos(pos);
    if (nextZone != m_zone) {
        m_zone = nextZone;
        postGripEvent(std::format("zone,{},{}", addressHex(), zoneName(m_zone)));
        damageSplitPreview();
    }
    damageDragLines();
}

void CUniversalOSGrip::dragEnd(PHLWINDOW window, const Vector2D& pos) {
    if (m_state != EGripState::Dragging)
        return;

    m_dragCurPos = pos;
    EGripZone z  = zoneForPos(pos);

    // Check flick velocity when no explicit edge zone was hit
    if (z == EGripZone::None && m_velocitySamples.size() >= 2) {
        const auto& front = m_velocitySamples.front();
        const auto& back  = m_velocitySamples.back();
        const double dt   = std::chrono::duration<double>(back.second - front.second).count();
        if (dt > 0.005) {
            const double vy = (back.first.y - front.first.y) / dt;
            if (vy < -950.0)
                z = EGripZone::Close;
            else if (vy > 950.0)
                z = EGripZone::Hide;
        }
    }

    postGripEvent("drop," + addressHex());
    m_zone = EGripZone::None;

    if (z == EGripZone::Close || z == EGripZone::Hide) {
        takeHome(window);
        fold(window, z);
    } else {
        if (auto dropMon = monitorAtPos(pos, monitor()); dropMon && dropMon->m_activeWorkspace &&
            window && window->m_workspace != dropMon->m_activeWorkspace) {
            const CBox curBox = windowGlobal();
            (void)Config::Actions::moveToWorkspace(dropMon->m_activeWorkspace, false, window);
            if (m_dragWasFloating)
                placeAt(window, curBox.pos(), curBox.size());
        }

        if (z == EGripZone::Left || z == EGripZone::Right) {
            side(window, z == EGripZone::Left);
            m_state = EGripState::Idle;
        } else {
            m_state = EGripState::Idle;
            settle(window);
        }
    }
    damageEntire();
}

void CUniversalOSGrip::takeHome(PHLWINDOW window) {
    if (!window)
        return;
    m_hasSavedSide  = true;
    m_savedPos      = m_winStartPos;
    m_savedSize     = m_winStartSize;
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
    if (window->sizeAnimation()->goal() != size) {
        window->sizeAnimation()->setValueAndWarp(size);
        window->sendWindowSize(true);
    }
    if (g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(window);
    damageTrio();
}

void CUniversalOSGrip::settle(PHLWINDOW window) {
    if (!window)
        return;
    if (!m_dragWasFloating && window->isFloating())
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, window);
    followLayout(window);
}

void CUniversalOSGrip::followLayout(PHLWINDOW window) {
    if (!window)
        return;
    window->sendWindowSize(true);
    if (g_pHyprRenderer)
        g_pHyprRenderer->damageWindow(window);
}

void CUniversalOSGrip::fold(PHLWINDOW window, EGripZone zone) {
    if (!window || (zone != EGripZone::Close && zone != EGripZone::Hide))
        return;

    syncClassCache();
    m_state          = EGripState::Folding;
    m_foldZone       = zone;
    m_flightT        = 0.0;
    m_flightDuration = 0.22 * g_slowmo;
    m_flightFrom     = windowGlobal();

    if (zone == EGripZone::Hide && m_hasTargetHide) {
        m_flightTo = m_targetHideBox;
    } else if (zone == EGripZone::Close && m_hasTargetClose) {
        m_flightTo = m_targetCloseBox;
    } else if (auto m = monitor()) {
        CBox mb = m->logicalBox();
        if (zone == EGripZone::Close)
            m_flightTo = CBox{mb.x + mb.width * 0.5 - 40.0, mb.y + 8.0, 80.0, 28.0};
        else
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

    m_flightFB.reset();
    m_state = EGripState::Held;

    if (m_foldZone == EGripZone::Close) {
        m_heldKind = EHeldKind::Closed;
        (void)Config::Actions::moveToWorkspace("special:universalos-closed", true, window);
        postGripEvent(std::format("closed,{},{}", addressHex(), m_cachedClass));
    } else {
        m_heldKind = EHeldKind::Hidden;
        (void)Config::Actions::moveToWorkspace("special:universalos-hidden", true, window);
        postGripEvent(std::format("hidden,{},{}", addressHex(), m_cachedClass));
    }
    damageEntire();
}

void CUniversalOSGrip::restore(PHLWINDOW window, bool focus) {
    if (!window)
        return;

    auto m  = monitor();
    auto ws = m ? m->m_activeWorkspace : nullptr;
    if (ws)
        (void)Config::Actions::moveToWorkspace(ws, false, window);

    m_heldKind = EHeldKind::None;
    m_state    = EGripState::Idle;
    m_flightFB.reset();

    if (focus)
        Desktop::focusState()->fullWindowFocus(window, Desktop::FOCUS_REASON_CLICK, nullptr, false);

    postGripEvent("restored," + addressHex());
    damageEntire();
}

void CUniversalOSGrip::side(PHLWINDOW window, bool left) {
    if (!window || !sideAllowed(window))
        return;

    auto m = monitor();
    if (!m)
        return;

    if (!m_hasSavedSide) {
        CBox wb         = windowGlobal();
        m_savedPos      = (m_state == EGripState::Dragging) ? m_winStartPos : wb.pos();
        m_savedSize     = (m_state == EGripState::Dragging) ? m_winStartSize : wb.size();
        m_savedFloating = (m_state == EGripState::Dragging) ? m_dragWasFloating : window->isFloating();
        m_hasSavedSide  = true;
    }

    const CBox   mb = m->logicalBoxMinusReserved();
    const double w  = mb.width * 0.5 - 12.0;
    const double h  = mb.height - 16.0;
    const double x  = mb.x + (left ? 8.0 : mb.width * 0.5 + 4.0);
    const double y  = mb.y + 8.0;

    placeAt(window, Vector2D{x, y}, Vector2D{w, h});
    syncClassCache();
    postGripEvent(std::format("side,{},{},{}", addressHex(), left ? "left" : "right", m_cachedClass));
}

bool CUniversalOSGrip::unside() {
    if (!m_hasSavedSide)
        return false;
    auto w = m_win.lock();
    if (!w)
        return false;

    placeAt(w, m_savedPos, m_savedSize);
    if (!m_savedFloating)
        (void)Config::Actions::floatWindow(Config::Actions::TOGGLE_ACTION_DISABLE, w);
    m_hasSavedSide = false;
    return true;
}

void CUniversalOSGrip::fill(PHLWINDOW window) {
    if (!window)
        return;
    (void)Config::Actions::fullscreenWindow(Fullscreen::FSMODE_MAXIMIZED, true, window);
}

void CUniversalOSGrip::setTarget(EGripZone kind, const CBox& box) {
    if (kind == EGripZone::Hide) {
        m_hasTargetHide = true;
        m_targetHideBox = box;
    } else if (kind == EGripZone::Close) {
        m_hasTargetClose = true;
        m_targetCloseBox = box;
    }
}

void CUniversalOSGrip::tick(double dt) {
    if (m_state == EGripState::Folding) {
        m_flightT += dt;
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
        m_demoT += dt;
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
    damageEntire();
}

std::string CUniversalOSGrip::heldJson() const {
    if (m_heldKind == EHeldKind::None)
        return "";
    const char* kindStr = (m_heldKind == EHeldKind::Closed) ? "closed" : "hidden";
    return std::format(R"({{"address":"{}","kind":"{}","class":"{}","title":"{}"}})",
                       addressHex(), kindStr, jsonEscape(m_cachedClass), jsonEscape(m_cachedTitle));
}

std::string CUniversalOSGrip::probeJson() const {
    return std::format(R"({{"address":"{}","valid":{},"isLight":{},"luminance":{:.3f},"stratum":"{}"}})",
                       addressHex(), m_probe.valid ? "true" : "false", m_probe.isLight ? "true" : "false",
                       m_probe.luminance, g_stratumRenderer.diag());
}
