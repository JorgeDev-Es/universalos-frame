#include "UniversalOSGrip.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <sstream>
#include <string>
#include <vector>

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/ipc/s1/S1.hpp>
#include <hyprland/src/managers/eventLoop/EventLoopManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/plugins/PluginAPI.hpp>

namespace {

HANDLE                        g_pHandle = nullptr;
SP<IPC::Socket1::SCommand>    g_cmd;
SP<CEventLoopTimer>           g_timer;
std::vector<CHyprSignalListener> g_listeners;

CUniversalOSGrip*                   g_activeDragGrip = nullptr;
CUniversalOSGrip*                   g_pressedDiscGrip  = nullptr;
CUniversalOSGrip*                   g_rightMenuGrip    = nullptr;
std::chrono::steady_clock::time_point g_lastTick;

std::vector<std::string> splitArgs(const std::string& cmd) {
    std::istringstream iss(cmd);
    std::vector<std::string> out;
    std::string tok;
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
            if (*it && (*it)->heldKind() != EHeldKind::None)
                return *it;
        }
        return nullptr;
    }
    return findGripByAddress(target);
}

IPC::Socket1::SResponse handleUniversalOSGripCmd(const IPC::Socket1::SRequest& req) {
    auto args = splitArgs(req.command);
    // args[0] is "universalosgrip"
    const std::string sub = (args.size() >= 2) ? args[1] : "";
    const std::string arg = (args.size() >= 3) ? args[2] : "active";

    if (sub.empty() || sub == "help" || sub == "-h" || sub == "--help") {
        return IPC::Socket1::SResponse{
            "universalos-frame (IPC: hyprctl universalosgrip <command> [args])\n"
            "\n"
            "Window actions (<target> = 0x<address> | active | last, default: active):\n"
            "  close  [target]   Fold window into special:universalos-closed\n"
            "  hide   [target]   Fold window into special:universalos-hidden\n"
            "  fill   [target]   Toggle maximized state\n"
            "  left   [target]   Snap window to left half\n"
            "  right  [target]   Snap window to right half\n"
            "  unside [target]   Restore saved pre-snap geometry\n"
            "  reopen [target]   Restore a closed/hidden window\n"
            "\n"
            "Batch & geometry:\n"
            "  reopen-all <0xaddr>...              Restore multiple held windows\n"
            "  target <0xaddr> hide|close x y w h  Set fold animation destination box\n"
            "\n"
            "Inspection & debug:\n"
            "  held                JSON list of closed/hidden windows\n"
            "  probe               JSON list of attached grips and luminance probes\n"
            "  slowmo [factor]     Set animation slow-motion factor (1.0 - 20.0, default: 1.0)\n"
            "  demo [kind]         Trigger grip demo (up|down|flick|left|right|short)\n"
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
            if (auto* g = findGripByAddress(args[i]); g && g->heldKind() != EHeldKind::None) {
                g->restore(g->window(), true);
                ++count;
            }
        }
        return IPC::Socket1::SResponse{std::format("{} back", count)};
    }

    if (sub == "target") {
        if (args.size() < 8)
            return IPC::Socket1::SResponse{"usage: target 0x<address> hide|close <x> <y> <w> <h>"};
        auto* g = findGripByAddress(args[2]);
        if (!g)
            return IPC::Socket1::SResponse{"no such window"};
        const double x = std::strtod(args[4].c_str(), nullptr);
        const double y = std::strtod(args[5].c_str(), nullptr);
        const double w = std::max(1.0, std::strtod(args[6].c_str(), nullptr));
        const double h = std::max(1.0, std::strtod(args[7].c_str(), nullptr));
        const EGripZone z = (args[3] == "close") ? EGripZone::Close : EGripZone::Hide;
        g->setTarget(z, CBox{x, y, w, h});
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
            "no such window (hyprctl universalosgrip close|hide|fill|left|right|unside|reopen 0x<address>|active|last; held; demo up|down|flick|left|right|short)"};

    auto w = g->window();
    if (sub == "reopen") {
        if (g->heldKind() == EHeldKind::None)
            return IPC::Socket1::SResponse{"not held"};
        g->restore(w, true);
        return IPC::Socket1::SResponse{"ok"};
    }
    if (sub == "close") {
        g->takeHome(w);
        g->fold(w, EGripZone::Close);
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
    g_pHandle  = handle;
    g_lastTick = std::chrono::steady_clock::now();

    auto stripPatch = [](const char* ver) -> std::string {
        std::string_view v = ver;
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

    g_listeners.push_back(Event::bus()->m_events.input.mouse.move.listen([](Vector2D pos, Event::SCallbackInfo&) {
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
            if (g_activeDragGrip) {
                auto* g          = g_activeDragGrip;
                g_activeDragGrip = nullptr;
                g->dragEnd(g->window(), pos);
                info.cancelled = true;
                return;
            }
            if (g_pressedDiscGrip) {
                auto* g           = g_pressedDiscGrip;
                const int idx     = g->pressedDisc();
                g_pressedDiscGrip = nullptr;
                g->setPressedDisc(-1);
                if (g->hitDisc(pos) == idx) {
                    auto w = g->window();
                    if (idx == 0) {
                        g->takeHome(w);
                        g->fold(w, EGripZone::Close);
                    } else if (idx == 1) {
                        g->takeHome(w);
                        g->fold(w, EGripZone::Hide);
                    } else if (idx == 2) {
                        g->fill(w);
                    }
                }
                info.cancelled = true;
                return;
            }
            if (g_rightMenuGrip) {
                auto* g         = g_rightMenuGrip;
                g_rightMenuGrip = nullptr;
                g->setRightMenuPressed(false);
                postGripEvent("menuup," + g->addressHex());
                info.cancelled = true;
                return;
            }
            return;
        }

        // Press handling
        for (auto it = g_grips.rbegin(); it != g_grips.rend(); ++it) {
            auto* g = *it;
            if (!g || !g->inTopBand(pos))
                continue;

            // Right click -> WindowMenu
            if (ev.button == 273) { // BTN_RIGHT
                g_rightMenuGrip = g;
                g->setRightMenuPressed(true);
                auto m              = g->monitor();
                const std::string mn = m ? m->m_name : "";
                const double lx     = m ? (pos.x - m->m_position.x) : pos.x;
                const double ly     = m ? (pos.y - m->m_position.y) : pos.y;
                postGripEvent(std::format("menu,{},{},{:.0f},{:.0f}", g->addressHex(), mn, lx, ly));
                info.cancelled = true;
                return;
            }

            // Left click -> disc or drag
            if (ev.button == 272) { // BTN_LEFT
                const int disc = g->hitDisc(pos);
                if (disc >= 0) {
                    g_pressedDiscGrip = g;
                    g->setPressedDisc(disc);
                } else {
                    g_activeDragGrip = g;
                    g->dragStart(g->window(), pos);
                }
                info.cancelled = true;
                return;
            }
        }
    }));

    g_timer = makeShared<CEventLoopTimer>(
        std::chrono::milliseconds(16),
        [](SP<CEventLoopTimer> self, void*) {
            const auto now = std::chrono::steady_clock::now();
            const double dt = std::chrono::duration<double>(now - g_lastTick).count();
            g_lastTick     = now;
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
        .description = "UniversalOS Stratum Mineral Alphabet & Chameleon Frame (GLES 3.2 SDF)",
        .author      = "UniversalOS",
        .version     = "0.3.1",
    };
}

APICALL EXPORT void PLUGIN_EXIT() {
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
}
