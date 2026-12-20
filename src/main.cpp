#include "Globals.hpp"
#include "LockManager.hpp"
#include "RenderOverlay.hpp"
#include "SocketServer.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/event/EventBus.hpp>
#include <hyprland/src/managers/SeatManager.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include <stdexcept>
#include <vector>

extern "C" {
#include <lauxlib.h>
#include <lua.h>
}

namespace {
    CFunctionHook* g_pRenderWindowHook     = nullptr;
    CFunctionHook* g_pFullWindowFocusHook  = nullptr;
    CFunctionHook* g_pRawWindowFocusHook   = nullptr;
    CFunctionHook* g_pSetKeyboardFocusHook = nullptr;
    CFunctionHook* g_pSetPointerFocusHook  = nullptr;
    bool           g_debugRectEnabled      = false;

    std::vector<CHyprSignalListener> g_listeners;

    using RenderWindowFn = void (*)(void*,
                                    Render::CRenderContext&,
                                    PHLWINDOW,
                                    PHLMONITOR,
                                    const Render::SWindowRenderPresentation&,
                                    const Time::steady_tp&,
                                    bool,
                                    Render::eRenderPassMode,
                                    bool,
                                    bool);

    using FullWindowFocusFn = void (*)(void*, PHLWINDOW, Desktop::eFocusReason, SP<CWLSurfaceResource>, bool);
    using RawWindowFocusFn  = void (*)(void*, PHLWINDOW, Desktop::eFocusReason, SP<CWLSurfaceResource>);
    using SetKeyboardFocusFn = void (*)(void*, SP<CWLSurfaceResource>);
    using SetPointerFocusFn  = void (*)(void*, SP<CWLSurfaceResource>, const Vector2D&);

    void hkRenderWindow(void* thisptr,
                        Render::CRenderContext& ctx,
                        PHLWINDOW pWindow,
                        PHLMONITOR pMonitor,
                        const Render::SWindowRenderPresentation& presentation,
                        const Time::steady_tp& now,
                        bool decorate,
                        Render::eRenderPassMode mode,
                        bool ignorePosition,
                        bool standalone) {
        if (pWindow && AppLock::LockManager::instance().isLocked(pWindow)) {
            const bool diagLog = AppLock::LockManager::instance().consumeDiagLog(pWindow);
            if (diagLog || (g_pDebug && g_pDebug->value())) {
                LOG(Hyprutils::CLI::LOG_DEBUG,
                    "[hypr-app-lock] hkRenderWindow locked app='{}' mode={} standalone={} ignorePos={} m_currentPass={}",
                    pWindow->metadata().appID(), static_cast<int>(mode), standalone, ignorePosition,
                    static_cast<const void*>(ctx.m_currentPass));
            }
            if (mode == Render::RENDER_PASS_ALL || mode == Render::RENDER_PASS_MAIN) {
                AppLock::RenderOverlay::drawLockedWindow(ctx, pWindow, pMonitor, presentation, ignorePosition, diagLog);
            }
            return;
        }

        reinterpret_cast<RenderWindowFn>(g_pRenderWindowHook->m_original)(
            thisptr, ctx, pWindow, pMonitor, presentation, now, decorate, mode, ignorePosition, standalone);
    }

    void hkFullWindowFocus(void* thisptr,
                           PHLWINDOW pWindow,
                           Desktop::eFocusReason reason,
                           SP<CWLSurfaceResource> surface,
                           bool forceFSCycle) {
        if (pWindow && AppLock::LockManager::instance().isLocked(pWindow))
            return;
        reinterpret_cast<FullWindowFocusFn>(g_pFullWindowFocusHook->m_original)(
            thisptr, pWindow, reason, surface, forceFSCycle);
    }

    void hkRawWindowFocus(void* thisptr,
                          PHLWINDOW pWindow,
                          Desktop::eFocusReason reason,
                          SP<CWLSurfaceResource> surface) {
        if (pWindow && AppLock::LockManager::instance().isLocked(pWindow))
            return;
        reinterpret_cast<RawWindowFocusFn>(g_pRawWindowFocusHook->m_original)(
            thisptr, pWindow, reason, surface);
    }

    void hkSetKeyboardFocus(void* thisptr, SP<CWLSurfaceResource> surf) {
        if (surf && AppLock::LockManager::instance().isLockedSurface(surf)) {
            surf = nullptr;
        }
        reinterpret_cast<SetKeyboardFocusFn>(g_pSetKeyboardFocusHook->m_original)(thisptr, surf);
    }

    void hkSetPointerFocus(void* thisptr, SP<CWLSurfaceResource> surf, const Vector2D& local) {
        if (surf && AppLock::LockManager::instance().isLockedSurface(surf)) {
            surf = nullptr;
        }
        reinterpret_cast<SetPointerFocusFn>(g_pSetPointerFocusHook->m_original)(thisptr, surf, local);
    }

    CFunctionHook* hookByDemangledSubstr(const std::string& searchName,
                                         const std::string& demangledSubstr,
                                         void* destination) {
        auto matches = HyprlandAPI::findFunctionsByName(PHANDLE, searchName);
        for (const auto& fn : matches) {
            if (fn.demangled.find(demangledSubstr) != std::string::npos) {
                auto* hook = HyprlandAPI::createFunctionHook(PHANDLE, fn.address, destination);
                if (hook && hook->hook())
                    return hook;
            }
        }
        return nullptr;
    }

    bool isPointerOverLockedWindow() {
        if (!g_pInputManager || AppLock::LockManager::instance().isPromptActive())
            return false;
        auto w = AppLock::LockManager::instance().windowAtPoint(g_pInputManager->getMouseCoordsInternal());
        return w && AppLock::LockManager::instance().isLocked(w);
    }

    SDispatchResult dispatchLock(std::string arg) {
        auto targets = AppLock::LockManager::instance().resolveTargetWindows(arg);
        if (targets.empty())
            return {.success = false, .error = "No matching window found"};
        for (const auto& w : targets)
            AppLock::LockManager::instance().lockWindow(w);
        return {.success = true, .error = ""};
    }

    SDispatchResult dispatchUnlock(std::string arg) {
        auto target = AppLock::LockManager::instance().resolveTargetWindow(arg, true);
        if (!target && g_pInputManager)
            target = AppLock::LockManager::instance().windowAtPoint(g_pInputManager->getMouseCoordsInternal());
        if (!target)
            return {.success = false, .error = "No target window found"};
        if (!AppLock::LockManager::instance().isLocked(target))
            return {.success = false, .error = "Window is not locked"};
        AppLock::LockManager::instance().triggerUnlockPrompt(target);
        return {.success = true, .error = ""};
    }

    SDispatchResult dispatchDebugRect(std::string) {
        g_debugRectEnabled = !g_debugRectEnabled;
        LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock] debugrect {}", g_debugRectEnabled ? "ENABLED" : "DISABLED");
        if (g_pHyprRenderer)
            g_pHyprRenderer->damageBox(CBox{0, 0, 10000, 10000});
        return {.success = true, .error = ""};
    }

    SDispatchResult dispatchToggle(std::string arg) {
        auto target = AppLock::LockManager::instance().resolveTargetWindow(arg);
        if (!target && g_pInputManager)
            target = AppLock::LockManager::instance().windowAtPoint(g_pInputManager->getMouseCoordsInternal());
        if (!target)
            return {.success = false, .error = "No target window found"};
        AppLock::LockManager::instance().toggleWindow(target);
        return {.success = true, .error = ""};
    }

    int luaLock(lua_State* L) {
        const char* arg = lua_gettop(L) >= 1 && lua_isstring(L, 1) ? lua_tostring(L, 1) : "";
        auto res        = dispatchLock(arg ? arg : "");
        lua_pushboolean(L, res.success);
        return 1;
    }

    int luaUnlock(lua_State* L) {
        const char* arg = lua_gettop(L) >= 1 && lua_isstring(L, 1) ? lua_tostring(L, 1) : "";
        auto res        = dispatchUnlock(arg ? arg : "");
        lua_pushboolean(L, res.success);
        return 1;
    }

    int luaToggle(lua_State* L) {
        const char* arg = lua_gettop(L) >= 1 && lua_isstring(L, 1) ? lua_tostring(L, 1) : "";
        auto res        = dispatchToggle(arg ? arg : "");
        lua_pushboolean(L, res.success);
        return 1;
    }

    int luaDebugRect(lua_State* L) {
        auto res = dispatchDebugRect("");
        lua_pushboolean(L, res.success);
        return 1;
    }
}

APICALL EXPORT std::string PLUGIN_API_VERSION() {
    return HYPRLAND_API_VERSION;
}

APICALL EXPORT PLUGIN_DESCRIPTION_INFO PLUGIN_INIT(HANDLE handle) {
    PHANDLE = handle;

    const std::string HASH        = __hyprland_api_get_hash();
    const std::string CLIENT_HASH = __hyprland_api_get_client_hash();
    if (HASH != CLIENT_HASH) {
        HyprlandAPI::addNotification(PHANDLE, "[hypr-app-lock] Hyprland version mismatch!", CHyprColor{1.0, 0.2, 0.2, 1.0}, 5000);
        throw std::runtime_error("[hypr-app-lock] Version mismatch");
    }

    // Config options
    g_pLockColor = makeShared<Config::Values::CColorValue>(
        "plugin:applock:lock_color",
        "Opaque background color for locked windows",
        0xFF1E1E2E);
    g_pLockText = makeShared<Config::Values::CStringValue>(
        "plugin:applock:lock_text",
        "Text displayed on locked windows",
        "Locked — Click to unlock");
    g_pAutoLockClasses = makeShared<Config::Values::CStringValue>(
        "plugin:applock:auto_lock_classes",
        "Comma-separated list of window classes to lock automatically",
        "");
    g_pInactivityTimeout = makeShared<Config::Values::CIntValue>(
        "plugin:applock:inactivity_timeout",
        "Minutes of inactivity before auto-locking unlocked auto-lock windows (0 = disabled)",
        0,
        Config::Values::SIntValueOptions{.min = 0, .max = 1440});
    g_pPromptBinary = makeShared<Config::Values::CStringValue>(
        "plugin:applock:prompt_binary",
        "Path to applock-prompt helper binary",
        "applock-prompt");
    g_pDebug = makeShared<Config::Values::CBoolValue>(
        "plugin:applock:debug",
        "Enable verbose debug logging for hypr-app-lock",
        false);

    HyprlandAPI::addConfigValueV2(PHANDLE, g_pLockColor);
    HyprlandAPI::addConfigValueV2(PHANDLE, g_pLockText);
    HyprlandAPI::addConfigValueV2(PHANDLE, g_pAutoLockClasses);
    HyprlandAPI::addConfigValueV2(PHANDLE, g_pInactivityTimeout);
    HyprlandAPI::addConfigValueV2(PHANDLE, g_pPromptBinary);
    HyprlandAPI::addConfigValueV2(PHANDLE, g_pDebug);

    // Function hooks
    {
        auto renderMatches = HyprlandAPI::findFunctionsByName(PHANDLE, "renderWindow");
        LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock] findFunctionsByName('renderWindow') returned {} match(es):", renderMatches.size());
        for (const auto& m : renderMatches) {
            LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock]   addr={} demangled='{}'", m.address, m.demangled);
        }
    }
    g_pRenderWindowHook = hookByDemangledSubstr("renderWindow", "IHyprRenderer::renderWindow", reinterpret_cast<void*>(&hkRenderWindow));
    if (!g_pRenderWindowHook)
        throw std::runtime_error("[hypr-app-lock] Failed to hook IHyprRenderer::renderWindow");

    g_pFullWindowFocusHook  = hookByDemangledSubstr("fullWindowFocus", "CFocusState::fullWindowFocus", reinterpret_cast<void*>(&hkFullWindowFocus));
    g_pRawWindowFocusHook   = hookByDemangledSubstr("rawWindowFocus", "CFocusState::rawWindowFocus", reinterpret_cast<void*>(&hkRawWindowFocus));
    g_pSetKeyboardFocusHook = hookByDemangledSubstr("setKeyboardFocus", "CSeatManager::setKeyboardFocus", reinterpret_cast<void*>(&hkSetKeyboardFocus));
    g_pSetPointerFocusHook  = hookByDemangledSubstr("setPointerFocus", "CSeatManager::setPointerFocus", reinterpret_cast<void*>(&hkSetPointerFocus));

    // Dispatchers
    HyprlandAPI::addDispatcherV2(PHANDLE, "applock:lock", dispatchLock);
    HyprlandAPI::addDispatcherV2(PHANDLE, "applock:unlock", dispatchUnlock);
    HyprlandAPI::addDispatcherV2(PHANDLE, "applock:toggle", dispatchToggle);
    HyprlandAPI::addDispatcherV2(PHANDLE, "applock:debugrect", dispatchDebugRect);

    // Lua API (hl.plugin.applock.lock / unlock / toggle / debugrect)
    HyprlandAPI::addLuaFunction(PHANDLE, "applock", "lock", luaLock);
    HyprlandAPI::addLuaFunction(PHANDLE, "applock", "unlock", luaUnlock);
    HyprlandAPI::addLuaFunction(PHANDLE, "applock", "toggle", luaToggle);
    HyprlandAPI::addLuaFunction(PHANDLE, "applock", "debugrect", luaDebugRect);

    // EventBus listeners
    auto& bus = Event::bus()->m_events;

    g_listeners.push_back(bus.window.open.listen([](PHLWINDOW w) {
        AppLock::LockManager::instance().onWindowOpen(w);
    }));
    g_listeners.push_back(bus.window.class_.listen([](PHLWINDOW w) {
        AppLock::LockManager::instance().onWindowClassChange(w);
    }));
    g_listeners.push_back(bus.window.destroy.listen([](PHLWINDOWREF w) {
        AppLock::LockManager::instance().onWindowDestroy(w);
    }));
    g_listeners.push_back(bus.window.active.listen([](PHLWINDOW w, Desktop::eFocusReason) {
        if (w && AppLock::LockManager::instance().isLocked(w) && Desktop::focusState()) {
            Desktop::focusState()->resetWindowFocus();
        }
    }));
    g_listeners.push_back(bus.config.reloaded.listen([]() {
        AppLock::LockManager::instance().onConfigReloaded();
    }));
    g_listeners.push_back(bus.tick.listen([]() {
        AppLock::LockManager::instance().onTick();
    }));
    g_listeners.push_back(bus.render.stage.listen([](Event::SRenderStageEvent e) {
        if (g_debugRectEnabled && e.stage == RENDER_POST_WINDOWS && e.context && e.monitor) {
            AppLock::RenderOverlay::drawDebugRect(e.context->get(), e.monitor);
        }
    }));

    // Input blocking & activity tracking
    g_listeners.push_back(bus.input.mouse.move.listen([](Vector2D, Event::SCallbackInfo&) {
        AppLock::LockManager::instance().recordActivity();
    }));
    g_listeners.push_back(bus.input.mouse.button.listen([](IPointer::SButtonEvent e, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (isPointerOverLockedWindow()) {
            info.cancelled = true;
            if (e.state == WL_POINTER_BUTTON_STATE_PRESSED && e.button == 272 && g_pInputManager) {
                auto w = AppLock::LockManager::instance().windowAtPoint(g_pInputManager->getMouseCoordsInternal());
                if (w && AppLock::LockManager::instance().isLocked(w))
                    AppLock::LockManager::instance().triggerUnlockPrompt(w);
            }
        }
    }));
    g_listeners.push_back(bus.input.mouse.axis.listen([](IPointer::SAxisEvent, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (isPointerOverLockedWindow())
            info.cancelled = true;
    }));
    g_listeners.push_back(bus.input.keyboard.key.listen([](IKeyboard::SKeyEvent, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (Desktop::focusState() && AppLock::LockManager::instance().isLocked(Desktop::focusState()->window()))
            info.cancelled = true;
    }));
    g_listeners.push_back(bus.input.touch.down.listen([](ITouch::SDownEvent e, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (!AppLock::LockManager::instance().isPromptActive()) {
            auto w = AppLock::LockManager::instance().windowAtPoint(e.pos);
            if (w && AppLock::LockManager::instance().isLocked(w)) {
                info.cancelled = true;
                AppLock::LockManager::instance().triggerUnlockPrompt(w);
            }
        }
    }));
    g_listeners.push_back(bus.input.touch.motion.listen([](ITouch::SMotionEvent e, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (!AppLock::LockManager::instance().isPromptActive()) {
            auto w = AppLock::LockManager::instance().windowAtPoint(e.pos);
            if (w && AppLock::LockManager::instance().isLocked(w))
                info.cancelled = true;
        }
    }));
    g_listeners.push_back(bus.input.tablet.tip.listen([](CTablet::STipEvent, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (isPointerOverLockedWindow())
            info.cancelled = true;
    }));
    g_listeners.push_back(bus.input.tablet.button.listen([](CTablet::SButtonEvent, Event::SCallbackInfo& info) {
        AppLock::LockManager::instance().recordActivity();
        if (isPointerOverLockedWindow())
            info.cancelled = true;
    }));

    AppLock::LockManager::instance().init();
    AppLock::SocketServer::instance().start();

    return {"hypr-appguard", "Lock specific application windows behind a password", "hypr-appguard contributors", "0.1.0"};
}

APICALL EXPORT void PLUGIN_EXIT() {
    g_listeners.clear();
    AppLock::SocketServer::instance().stop();
    AppLock::LockManager::instance().shutdown();
    AppLock::RenderOverlay::invalidateTexture();

    auto removeHook = [](CFunctionHook*& hook) {
        if (hook) {
            HyprlandAPI::removeFunctionHook(PHANDLE, hook);
            hook = nullptr;
        }
    };

    removeHook(g_pRenderWindowHook);
    removeHook(g_pFullWindowFocusHook);
    removeHook(g_pRawWindowFocusHook);
    removeHook(g_pSetKeyboardFocusHook);
    removeHook(g_pSetPointerFocusHook);

    HyprlandAPI::removeLuaFunction(PHANDLE, "applock", "lock");
    HyprlandAPI::removeLuaFunction(PHANDLE, "applock", "unlock");
    HyprlandAPI::removeLuaFunction(PHANDLE, "applock", "toggle");
    HyprlandAPI::removeLuaFunction(PHANDLE, "applock", "debugrect");

    HyprlandAPI::removeDispatcher(PHANDLE, "applock:lock");
    HyprlandAPI::removeDispatcher(PHANDLE, "applock:unlock");
    HyprlandAPI::removeDispatcher(PHANDLE, "applock:toggle");
    HyprlandAPI::removeDispatcher(PHANDLE, "applock:debugrect");
}
