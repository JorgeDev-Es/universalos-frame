#include "UniversalOSGrip.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <format>
#include <linux/input-event-codes.h>
#include <sstream>
#include <string>
#include <vector>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>
#include <hyprland/src/render/OpenGL.hpp>

namespace {

constexpr double   kDragThresholdPx   = 6.0;
constexpr uint32_t kDoubleClickMs     = 350;
constexpr double   kDoubleClickDistPx = 10.0;

HANDLE                           g_pHandle = nullptr;
SP<IPC::Socket1::SCommand>       g_cmd;
SP<CEventLoopTimer>              g_timer;
std::vector<CHyprSignalListener> g_listeners;

CUniversalOSGrip*                     g_activeDragGrip    = nullptr;
SP<CSeatGrab>                         g_dragSeatGrab;
CUniversalOSGrip*                     g_pendingPressGrip  = nullptr;
Vector2D                              g_pendingPressPos;
CUniversalOSGrip*                     g_menuOpenGrip      = nullptr;
CUniversalOSGrip*                     g_pressedMenuGrip   = nullptr;
bool                                  g_swallowRightUp    = false;
bool                                  g_leftSuperDown     = false;
bool                                  g_rightSuperDown    = false;
CUniversalOSGrip*                     g_lastClickGrip     = nullptr;
uint32_t                              g_lastClickTimeMs   = 0;
Vector2D                              g_lastClickPos;
std::chrono::steady_clock::time_point g_lastTick;

void acquireDragSeatGrab() {
    if (!g_pSeatManager || g_dragSeatGrab)
        return;
    if (g_pSeatManager->m_seatGrab)
        return;
    g_dragSeatGrab             = makeShared<CSeatGrab>();
    g_dragSeatGrab->m_pointer  = true;
    g_dragSeatGrab->m_keyboard = false;
    g_pSeatManager->setGrab(g_dragSeatGrab);
    g_pSeatManager->setPointerFocus(nullptr, {});
}

void releaseDragSeatGrab() {
    if (!g_dragSeatGrab)
        return;
    auto grab = std::move(g_dragSeatGrab);
    g_dragSeatGrab.reset();
    if (g_pSeatManager && g_pSeatManager->m_seatGrab == grab)
        g_pSeatManager->setGrab(nullptr);
}

void clearGripPointers(CUniversalOSGrip* g) {
    if (g_activeDragGrip == g) {
        g_activeDragGrip = nullptr;
        releaseDragSeatGrab();
    }
    if (g_pendingPressGrip == g) g_pendingPressGrip = nullptr;
    if (g_menuOpenGrip == g)     g_menuOpenGrip = nullptr;
    if (g_pressedMenuGrip == g)  g_pressedMenuGrip = nullptr;
    if (g_lastClickGrip == g)    g_lastClickGrip = nullptr;
}

void closeActiveMenuIfAny(CUniversalOSGrip* except = nullptr) {
    if (g_menuOpenGrip && g_menuOpenGrip != except) {
        g_menuOpenGrip->closeMenu();
        g_menuOpenGrip = nullptr;
    }
    if (g_pressedMenuGrip && g_pressedMenuGrip != except) {
        g_pressedMenuGrip->setPressedMenuBtn(-1);
        g_pressedMenuGrip = nullptr;
    }
}

std::vector<std::string> splitArgs(const std::string& cmd) {
    std::istringstream       iss(cmd);
    std::vector<std::string> out;
    std::string              tok;
    while (iss >> tok)
        out.push_back(tok);
    return out;
}

CUniversalOSGrip* resolveGripTarget(const std::string& target) {
    if (target.empty() || target == "active") {
        return findGripByWindow(Desktop::focusState()->window());
    }
    if (target == "last") {
        for (auto it = g_grips.rbegin(); it != g_grips.rend(); ++it) {
            if (*it && (*it)->isInHiddenWorkspace())
                return *it;
        }
        return nullptr;
    }
    return findGripByAddress(target);
}

IPC::Socket1::SResponse handleUniversalOSGripCmd(const IPC::Socket1::SRequest& req) {
    auto              args = splitArgs(req.command);
    const std::string sub  = (args.size() >= 2) ? args[1] : "";
    const std::string arg  = (args.size() >= 3) ? args[2] : "active";

    if (sub.empty() || sub == "help" || sub == "-h" || sub == "--help") {
        return IPC::Socket1::SResponse{
            "universalos-frame (IPC: hyprctl universalosgrip <command> [args])\n"
            "\n"
            "Window actions (<target> = 0x<address> | active | last, default: active):\n"
            "  hide   [target]   Fold window into special:universalos-hidden\n"
            "  fill   [target]   Toggle maximized state (same as Super+D)\n"
            "  tile   [target]   Return window to tiled mode\n"
            "  left   [target]   Tile window on the left side\n"
            "  right  [target]   Tile window on the right side\n"
            "  unside [target]   Restore saved pre-snap geometry\n"
            "  menu   [target]   Toggle expanded Liquid Glass frame menu\n"
            "  reopen [target]   Restore a hidden window\n"
            "\n"
            "Batch & geometry:\n"
            "  reopen-all <0xaddr>...         Restore multiple held windows\n"
            "  target <0xaddr> hide x y w h   Set fold animation destination box\n"
            "\n"
            "Inspection & debug:\n"
            "  held                JSON list of hidden windows\n"
            "  probe               JSON list of attached grips and luminance probes\n"
            "  slowmo [factor]     Set animation slow-motion factor (1.0 - 20.0, default: 1.0)\n"
            "  demo [kind]         Trigger grip demo (up|down|flick|left|right|short|menu)\n"
            "  help                Show this help message"
        };
    }

    if (sub == "slowmo") {
        if (args.size() >= 3)
            g_slowmo = std::clamp(std::strtod(args[2].c_str(), nullptr), 1.0, 20.0);
        else
            g_slowmo = 1.0;
        return IPC::Socket1::SResponse{std::format("slowmo {}", g_slowmo)};
    }

    if (sub == "held") {
        std::string json = "[";
        for (auto* g : g_grips) {
            if (!g)
                continue;
            std::string item = g->heldJson();
            if (!item.empty()) {
                if (json.size() > 1)
                    json += ",";
                json += item;
            }
        }
        json += "]";
        return IPC::Socket1::SResponse{json};
    }

    if (sub == "probe") {
        std::string json = "[";
        for (auto* g : g_grips) {
            if (!g)
                continue;
            if (json.size() > 1)
                json += ",";
            json += g->probeJson();
        }
        json += "]";
        return IPC::Socket1::SResponse{json};
    }

    if (sub == "reopen-all") {
        int count = 0;
        for (size_t i = 2; i < args.size(); ++i) {
            if (auto* g = findGripByAddress(args[i]); g && g->isInHiddenWorkspace()) {
                g->restore(g->window(), true);
                ++count;
            }
        }
        return IPC::Socket1::SResponse{std::format("{} back", count)};
    }

    if (sub == "target") {
        if (args.size() < 8)
            return IPC::Socket1::SResponse{"usage: target 0x<address> hide <x> <y> <w> <h>"};
        auto* g = findGripByAddress(args[2]);
        if (!g)
            return IPC::Socket1::SResponse{"no such window"};
        if (args[3] != "hide")
            return IPC::Socket1::SResponse{"usage: target 0x<address> hide <x> <y> <w> <h>"};
        const double x = std::strtod(args[4].c_str(), nullptr);
        const double y = std::strtod(args[5].c_str(), nullptr);
        const double w = std::max(1.0, std::strtod(args[6].c_str(), nullptr));
        const double h = std::max(1.0, std::strtod(args[7].c_str(), nullptr));
        g->setTarget(EGripZone::Hide, CBox{x, y, w, h});
        return IPC::Socket1::SResponse{"ok"};
    }

    if (sub == "demo") {
        auto* g = resolveGripTarget("active");
        if (!g)
            return IPC::Socket1::SResponse{"no focused window with a grip"};
        g->demo(args.size() >= 3 ? args[2] : "down", 0.6);
        return IPC::Socket1::SResponse{"ok"};
    }

    auto* g = resolveGripTarget(arg);
    if (!g)
        return IPC::Socket1::SResponse{
            "no such window (hyprctl universalosgrip hide|fill|tile|left|right|unside|menu|reopen 0x<address>|active|last; held; demo menu)"};

    auto w = g->window();
    if (sub == "reopen") {
        if (!g->isInHiddenWorkspace())
            return IPC::Socket1::SResponse{"not held"};
        g->restore(w, true);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "hide") {
        g->takeHome(w);
        g->fold(w, EGripZone::Hide);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "fill") {
        g->fill(w);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "tile") {
        g->tile(w);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "left") {
        g->side(w, true);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "right") {
        g->side(w, false);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "unside") {
        if (!g->unside())
            return IPC::Socket1::SResponse{"nothing to undo"};
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "menu") {
        closeActiveMenuIfAny(g);
        g->toggleMenu();
        g_menuOpenGrip = g->isMenuOpen() ? g : nullptr;
        return IPC::Socket1::SResponse{g->isMenuOpen() ? "open" : "closed"};
    }

    return IPC::Socket1::SResponse{"unknown: " + sub};
}

void attachGripToWindow(PHLWINDOW w) {
    if (!w || w->isHidden())
        return;
    if (findGripByWindow(w))
        return;
    auto grip = makeShared<CUniversalOSGrip>(w);
    HyprlandAPI::addWindowDecoration(g_pHandle, w, grip);
    grip->damageEntire();
}

} // namespace

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    g_pHandle         = handle;
    g_lastTick        = std::chrono::steady_clock::now();
    g_onGripDestroyed = clearGripPointers;

    auto stripPatch = [](const char* ver) -> std::string {
        std::string_view v   = ver;
        auto             dot = v.find_last_of('.');
        return dot == std::string_view::npos ? std::string{v} : std::string{v.substr(0, dot)};
    };
    const std::string hash       = __hyprland_api_get_hash();
    const std::string clientHash = std::format("{}_aq_{}_hu_{}_hg_{}_hc_{}_hlg_{}", GIT_COMMIT_HASH,
                                               stripPatch(AQUAMARINE_VERSION), stripPatch(HYPRUTILS_VERSION),
                                               stripPatch(HYPRGRAPHICS_VERSION), stripPatch(HYPRCURSOR_VERSION),
                                               stripPatch(HYPRLANG_VERSION));
    if (hash != clientHash) {
        HyprlandAPI::addNotification(handle, "[universalos-frame] version mismatch", CHyprColor{1.0f, 0.25f, 0.25f, 1.0f}, 5000);
        throw std::runtime_error("[universalos-frame] built for another Hyprland; not loaded");
    }

    g_listeners.push_back(Event::bus()->m_events.window.open.listen([](PHLWINDOW w) {
        attachGripToWindow(w);
    }));

    g_listeners.push_back(Event::bus()->m_events.window.moveToWorkspace.listen([](PHLWINDOW w, PHLWORKSPACE ws) {
        if (auto* g = findGripByWindow(w))
            g->onMovedToWorkspace(ws);
    }));

    g_listeners.push_back(Event::bus()->m_events.monitor.removed.listen([](PHLMONITOR mon) {
        if (mon)
            g_liquidGlassRenderer.releaseMonitor(mon->m_id);
    }));

    g_listeners.push_back(Event::bus()->m_events.input.keyboard.key.listen([](IKeyboard::SKeyEvent ev, Event::SCallbackInfo& info) {
        if (ev.keycode == KEY_LEFTMETA || ev.keycode == KEY_RIGHTMETA) {
            const bool down = (ev.state == WL_KEYBOARD_KEY_STATE_PRESSED);
            if (ev.keycode == KEY_LEFTMETA)
                g_leftSuperDown = down;
            else
                g_rightSuperDown = down;
            if (g_activeDragGrip && g_pInputManager) {
                g_activeDragGrip->setSuperDrag(g_leftSuperDown || g_rightSuperDown,
                                               g_pInputManager->getMouseCoordsInternal());
            }
            return;
        }
        if (g_menuOpenGrip && ev.state == WL_KEYBOARD_KEY_STATE_PRESSED && ev.keycode == KEY_ESC) {
            closeActiveMenuIfAny();
            info.cancelled = true;
        }
    }));

    g_listeners.push_back(Event::bus()->m_events.input.mouse.move.listen([](Vector2D pos, Event::SCallbackInfo&) {
        if (g_pendingPressGrip) {
            const double dist = std::hypot(pos.x - g_pendingPressPos.x, pos.y - g_pendingPressPos.y);
            if (dist >= kDragThresholdPx) {
                auto* g            = g_pendingPressGrip;
                g_pendingPressGrip = nullptr;
                g_lastClickGrip    = nullptr;
                g->setPressed(false);
                g_activeDragGrip = g;
                acquireDragSeatGrab();
                const bool superHeld = g_leftSuperDown || g_rightSuperDown ||
                                       (g_pInputManager && (g_pInputManager->getModsFromAllKBs() & Input::HL_MODIFIER_META));
                g->dragStart(g->window(), g_pendingPressPos, superHeld);
                g->onMove(pos);
            }
            return;
        }

        if (g_activeDragGrip) {
            g_activeDragGrip->onMove(pos);
            return;
        }

        for (auto* g : g_grips) {
            if (g)
                g->updateHover(pos);
        }
    }));

    g_listeners.push_back(Event::bus()->m_events.input.mouse.button.listen([](IPointer::SButtonEvent ev, Event::SCallbackInfo& info) {
        if (!g_pInputManager)
            return;
        const Vector2D pos = g_pInputManager->getMouseCoordsInternal();

        // Release handling
        if (ev.state == WL_POINTER_BUTTON_STATE_RELEASED) {
            if (ev.button == BTN_RIGHT && g_swallowRightUp) {
                g_swallowRightUp = false;
                info.cancelled   = true;
                return;
            }
            if (g_activeDragGrip) {
                auto* g          = g_activeDragGrip;
                g_activeDragGrip = nullptr;
                g->dragEnd(g->window(), pos);
                releaseDragSeatGrab();
                info.cancelled = true;
                return;
            }
            if (g_pendingPressGrip) {
                auto* g            = g_pendingPressGrip;
                g_pendingPressGrip = nullptr;
                g->setPressed(false);
                g_lastClickGrip   = g;
                g_lastClickTimeMs = ev.timeMs;
                g_lastClickPos    = g_pendingPressPos;
                info.cancelled    = true;
                return;
            }
            if (g_pressedMenuGrip) {
                auto* g           = g_pressedMenuGrip;
                const int idx     = g->pressedMenuBtn();
                g_pressedMenuGrip = nullptr;
                g->setPressedMenuBtn(-1);
                if (g->hitMenuButton(pos) == idx) {
                    if (g_menuOpenGrip == g)
                        g_menuOpenGrip = nullptr;
                    g->activateMenuButton(idx);
                }
                info.cancelled = true;
                return;
            }
            return;
        }

        // Press handling: first check an already-expanded Liquid Glass menu
        if (g_menuOpenGrip && g_menuOpenGrip->inMenuBox(pos)) {
            if (ev.button == BTN_RIGHT) {
                g_menuOpenGrip->closeMenu();
                g_menuOpenGrip   = nullptr;
                g_swallowRightUp = true;
                info.cancelled   = true;
                return;
            }
            if (ev.button == BTN_LEFT) {
                const int btn = g_menuOpenGrip->hitMenuButton(pos);
                if (btn >= 0) {
                    g_pressedMenuGrip = g_menuOpenGrip;
                    g_menuOpenGrip->setPressedMenuBtn(btn);
                }
                info.cancelled = true;
                return;
            }
            return;
        }

        // Clicking outside an open menu dismisses it
        if (g_menuOpenGrip)
            closeActiveMenuIfAny();

        // Hit-test frame pills (topmost / newest first)
        for (auto it = g_grips.rbegin(); it != g_grips.rend(); ++it) {
            auto* g = *it;
            if (!g || !g->inTopBand(pos))
                continue;

            // Right click -> expand/collapse rounded Liquid Glass window menu
            if (ev.button == BTN_RIGHT) {
                closeActiveMenuIfAny(g);
                g->toggleMenu();
                g_menuOpenGrip   = g->isMenuOpen() ? g : nullptr;
                g_swallowRightUp = true;
                info.cancelled   = true;
                return;
            }

            // Left click -> double-click (maximize / hide if maximized) or pending drag (tile -> float)
            if (ev.button == BTN_LEFT) {
                const bool isDoubleClick =
                    (g_lastClickGrip == g) &&
                    ((ev.timeMs - g_lastClickTimeMs) <= kDoubleClickMs) &&
                    (std::hypot(pos.x - g_lastClickPos.x, pos.y - g_lastClickPos.y) <= kDoubleClickDistPx);

                if (isDoubleClick) {
                    g_lastClickGrip = nullptr;
                    g->doubleClick(g->window());
                    info.cancelled = true;
                    return;
                }

                g_pendingPressGrip = g;
                g_pendingPressPos  = pos;
                g->setPressed(true, pos);
                info.cancelled = true;
                return;
            }
        }
    }));

    g_timer = makeShared<CEventLoopTimer>(
        std::chrono::milliseconds(16),
        [](SP<CEventLoopTimer> self, void*) {
            const auto   now = std::chrono::steady_clock::now();
            const double dt  = std::chrono::duration<double>(now - g_lastTick).count();
            g_lastTick       = now;
            for (auto* g : g_grips) {
                if (g)
                    g->tick(dt);
            }
            self->updateTimeout(std::chrono::milliseconds(16));
        },
        nullptr);

    if (g_pEventLoopManager)
        g_pEventLoopManager->addTimer(g_timer);

    g_cmd = IPC::Socket1::sock()->registerCommand(IPC::Socket1::SCommand{
        .name    = "universalosgrip",
        .match   = IPC::Socket1::COMMAND_MATCH_PREFIX,
        .handler = handleUniversalOSGripCmd,
    });

    if (Desktop::windowState()) {
        for (const auto& w : Desktop::windowState()->windows()) {
            attachGripToWindow(w);
        }
    }

    return {
        .name        = "universalos-frame",
        .description = "UniversalOS Liquid Glass Window Frame & Stratum Controls (GLES 3.2 SDF)",
        .author      = "UniversalOS",
        .version     = "0.4.0",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_onGripDestroyed = nullptr;
    releaseDragSeatGrab();
    if (g_timer) {
        g_timer->cancel();
        if (g_pEventLoopManager)
            g_pEventLoopManager->removeTimer(g_timer);
        g_timer.reset();
    }
    if (g_cmd && IPC::Socket1::sock())
        IPC::Socket1::sock()->unregisterCommand(g_cmd);
    g_cmd.reset();
    g_listeners.clear();
    if (Render::GL::g_pHyprOpenGL)
        Render::GL::g_pHyprOpenGL->makeEGLCurrent();
    g_liquidGlassRenderer.destroy();
}
