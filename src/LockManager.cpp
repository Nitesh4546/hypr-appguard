#include "LockManager.hpp"
#include "Auth.hpp"
#include "Globals.hpp"
#include "RenderOverlay.hpp"
#include "SocketServer.hpp"

#include <hyprland/src/Compositor.hpp>
#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/state/FocusState.hpp>
#include <hyprland/src/desktop/state/WindowState.hpp>
#include <hyprland/src/desktop/view/Popup.hpp>
#include <hyprland/src/desktop/view/WLSurface.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/managers/input/InputManager.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <sstream>
#include <sys/wait.h>
#include <unistd.h>

namespace AppLock {

    namespace {
        std::string trim(const std::string& s) {
            size_t start = 0;
            while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
                ++start;
            size_t end = s.size();
            while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
                --end;
            return s.substr(start, end - start);
        }

        std::string toLower(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
            return s;
        }
    }

    LockManager& LockManager::instance() {
        static LockManager inst;
        return inst;
    }

    void LockManager::init() {
        parseAutoLockClasses();
        m_lastActivity = std::chrono::steady_clock::now();
        if (Desktop::windowState()) {
            for (const auto& w : Desktop::windowState()->windows()) {
                onWindowOpen(w);
            }
        }
    }

    void LockManager::shutdown() {
        m_tickListener.reset();
        m_lockedWindows.clear();
        m_needsDiagLog.clear();
        m_autoLockClasses.clear();
        m_pendingUnlockWindow.reset();
        m_promptActive = false;
    }

    bool LockManager::consumeDiagLog(PHLWINDOW pWindow) {
        if (!pWindow)
            return false;
        return m_needsDiagLog.erase(reinterpret_cast<uintptr_t>(pWindow.get())) > 0;
    }

    bool LockManager::isLocked(PHLWINDOW pWindow) const {
        if (!pWindow)
            return false;
        return m_lockedWindows.contains(reinterpret_cast<uintptr_t>(pWindow.get()));
    }

    bool LockManager::isLockedSurface(SP<CWLSurfaceResource> surf) const {
        if (!surf || m_lockedWindows.empty() || !Desktop::windowState())
            return false;

        if (auto hlSurf = Desktop::View::CWLSurface::fromResource(surf); hlSurf) {
            if (auto view = hlSurf->view(); view) {
                if (auto win = Desktop::View::CWindow::fromView(view); win && isLocked(win))
                    return true;
            }
        }

        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w || !isLocked(w))
                continue;
            if (w->wlSurface() && w->wlSurface()->resource() == surf)
                return true;
            if (auto head = w->popupHead(); head) {
                bool matched = false;
                head->breadthfirst(
                    [&](SP<Desktop::View::CPopup> popup, void*) {
                        if (!matched && popup && popup->wlSurface() && popup->wlSurface()->resource() == surf)
                            matched = true;
                    },
                    nullptr);
                if (matched)
                    return true;
            }
        }
        return false;
    }

    bool LockManager::isClassAutoLocked(const std::string& appClass) const {
        if (appClass.empty())
            return false;
        return m_autoLockClasses.contains(toLower(appClass));
    }

    void LockManager::damageAndRefresh(PHLWINDOW pWindow) {
        if (!pWindow)
            return;
        if (g_pHyprRenderer) {
            g_pHyprRenderer->damageWindow(pWindow, true);
            g_pHyprRenderer->damageBox(pWindow->getFullWindowBoundingBox());
            if (auto mon = pWindow->m_monitor.lock(); mon) {
                mon->m_damage.damageEntire();
                g_pHyprRenderer->damageMonitor(mon);
                mon->scheduleFrame(Aquamarine::IOutput::AQ_SCHEDULE_DAMAGE);
            }
        }
    }

    void LockManager::focusFallbackWindow(PHLWINDOW excluded) {
        if (!Desktop::focusState() || Desktop::focusState()->window() != excluded)
            return;

        Desktop::focusState()->resetWindowFocus();

        if (!Desktop::windowState())
            return;

        PHLWORKSPACE activeWs = excluded ? excluded->m_workspace : nullptr;
        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w || w == excluded || !w->mapped() || isLocked(w))
                continue;
            if (activeWs && w->m_workspace != activeWs)
                continue;
            Desktop::focusState()->fullWindowFocus(w, Desktop::FOCUS_REASON_OTHER);
            return;
        }
    }

    void LockManager::lockWindow(PHLWINDOW pWindow) {
        if (!pWindow)
            return;
        const auto key = reinterpret_cast<uintptr_t>(pWindow.get());
        if (m_lockedWindows.contains(key))
            return;

        m_lockedWindows.insert(key);
        m_needsDiagLog.insert(key);

        focusFallbackWindow(pWindow);
        damageAndRefresh(pWindow);
    }

    void LockManager::unlockWindow(PHLWINDOW pWindow) {
        if (!pWindow)
            return;
        const auto key = reinterpret_cast<uintptr_t>(pWindow.get());
        m_needsDiagLog.erase(key);
        if (!m_lockedWindows.erase(key))
            return;

        LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock] unlockWindow app='{}' mon={}",
            pWindow->metadata().appID(),
            pWindow->m_monitor.lock() ? pWindow->m_monitor.lock()->m_name : "null");

        damageAndRefresh(pWindow);
        if (Desktop::focusState())
            Desktop::focusState()->fullWindowFocus(pWindow, Desktop::FOCUS_REASON_OTHER);
    }

    void LockManager::toggleWindow(PHLWINDOW pWindow) {
        if (!pWindow)
            return;
        if (isLocked(pWindow))
            triggerUnlockPrompt(pWindow);
        else
            lockWindow(pWindow);
    }

    PHLWINDOW LockManager::resolveTargetWindow(const std::string& arg, bool preferLocked) const {
        const std::string trimmed = trim(arg);
        if (trimmed.empty()) {
            if (preferLocked && g_pInputManager) {
                if (auto hovered = windowAtPoint(g_pInputManager->getMouseCoordsInternal()); hovered && isLocked(hovered))
                    return hovered;
            }
            if (Desktop::focusState() && Desktop::focusState()->window())
                return Desktop::focusState()->window();
            if (g_pInputManager)
                return windowAtPoint(g_pInputManager->getMouseCoordsInternal());
            return nullptr;
        }

        if (!Desktop::windowState())
            return nullptr;

        // Check hex address (e.g. 0x55aabbccdd)
        if (trimmed.starts_with("0x") || trimmed.starts_with("0X")) {
            try {
                const uintptr_t targetAddr = std::stoull(trimmed, nullptr, 16);
                for (const auto& w : Desktop::windowState()->windows()) {
                    if (w && reinterpret_cast<uintptr_t>(w.get()) == targetAddr)
                        return w;
                }
            } catch (...) {}
        }

        // Match by class (appID): prefer hovered window, then first locked window, then first mapped window
        const std::string lowerArg = toLower(trimmed);
        if (g_pInputManager) {
            if (auto hovered = windowAtPoint(g_pInputManager->getMouseCoordsInternal());
                hovered && hovered->mapped() && toLower(hovered->metadata().appID()) == lowerArg) {
                if (!preferLocked || isLocked(hovered))
                    return hovered;
            }
        }

        PHLWINDOW firstMapped = nullptr;
        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w || !w->mapped())
                continue;
            if (toLower(w->metadata().appID()) == lowerArg) {
                if (isLocked(w))
                    return w;
                if (!firstMapped)
                    firstMapped = w;
            }
        }

        return firstMapped;
    }

    std::vector<PHLWINDOW> LockManager::resolveTargetWindows(const std::string& arg) const {
        std::vector<PHLWINDOW> result;
        const std::string trimmed = trim(arg);
        if (trimmed.empty()) {
            if (auto w = resolveTargetWindow(""); w)
                result.push_back(w);
            return result;
        }

        if (trimmed.starts_with("0x") || trimmed.starts_with("0X")) {
            if (auto w = resolveTargetWindow(trimmed); w)
                result.push_back(w);
            return result;
        }

        if (!Desktop::windowState())
            return result;

        const std::string lowerArg = toLower(trimmed);
        for (const auto& w : Desktop::windowState()->windows()) {
            if (!w || !w->mapped())
                continue;
            if (toLower(w->metadata().appID()) == lowerArg)
                result.push_back(w);
        }
        return result;
    }

    PHLWINDOW LockManager::windowAtPoint(const Vector2D& pos) const {
        if (!Desktop::windowState())
            return nullptr;

        // Iterate in reverse (topmost window first)
        const auto& windows = Desktop::windowState()->windows();
        for (auto it = windows.rbegin(); it != windows.rend(); ++it) {
            const auto& w = *it;
            if (!w || !w->mapped() || w->isHidden())
                continue;
            if (w->m_workspace && w->m_monitor) {
                auto mon = w->m_monitor.lock();
                if (mon && mon->m_activeWorkspace != w->m_workspace && !w->onSpecialWorkspace())
                    continue;
            }
            const CBox box = w->getWindowMainSurfaceBox();
            if (box.containsPoint(pos))
                return w;
        }
        return nullptr;
    }

    void LockManager::triggerUnlockPrompt(PHLWINDOW pWindow) {
        if (!pWindow || !isLocked(pWindow))
            return;

        if (!Auth::hasPasswordConfigured()) {
            HyprlandAPI::addNotification(
                PHANDLE,
                "[hypr-app-lock] No password configured. Run applock-setpass first.",
                CHyprColor{1.0, 0.4, 0.2, 1.0},
                5000);
            return;
        }

        if (m_promptActive)
            return;

        m_pendingUnlockWindow = pWindow;
        m_promptActive        = true;

        const std::string binary = (g_pPromptBinary && !g_pPromptBinary->value().empty())
                                       ? g_pPromptBinary->value()
                                       : std::string("applock-prompt");
        const std::string sockPath = SocketServer::instance().socketPath();
        const std::string title    = pWindow->metadata().appID().empty() ? "Locked Window" : pWindow->metadata().appID();

        std::string outputName;
        std::string xStr, yStr;
        if (auto mon = pWindow->m_monitor.lock(); mon) {
            outputName = mon->m_name;
            if (!pWindow->m_workspace || pWindow->m_workspace == mon->m_activeWorkspace || pWindow->onSpecialWorkspace()) {
                const CBox box = pWindow->getWindowMainSurfaceBox();
                const int cx   = static_cast<int>(std::lround(box.x - mon->m_position.x + box.w * 0.5));
                const int cy   = static_cast<int>(std::lround(box.y - mon->m_position.y + box.h * 0.5));
                xStr           = std::to_string(cx);
                yStr           = std::to_string(cy);
            }
        }

        pid_t pid = fork();
        if (pid == 0) {
            pid_t pid2 = fork();
            if (pid2 == 0) {
                setsid();
                std::vector<const char*> args;
                args.push_back(binary.c_str());
                args.push_back("--socket");
                args.push_back(sockPath.c_str());
                args.push_back("--title");
                args.push_back(title.c_str());
                if (!outputName.empty()) {
                    args.push_back("--output");
                    args.push_back(outputName.c_str());
                }
                if (!xStr.empty() && !yStr.empty()) {
                    args.push_back("--x");
                    args.push_back(xStr.c_str());
                    args.push_back("--y");
                    args.push_back(yStr.c_str());
                }
                args.push_back(nullptr);
                execvp(binary.c_str(), const_cast<char* const*>(args.data()));
                _exit(127);
            }
            _exit(0);
        } else if (pid > 0) {
            int status = 0;
            waitpid(pid, &status, 0);
        }
    }

    bool LockManager::verifyAndUnlock(const std::string& password, std::string& errorOut) {
        if (!Auth::verifyPassword(password, errorOut))
            return false;

        auto target = m_pendingUnlockWindow.lock();
        m_pendingUnlockWindow.reset();
        m_promptActive = false;

        if (target)
            unlockWindow(target);

        return true;
    }

    void LockManager::cancelUnlockPrompt() {
        m_pendingUnlockWindow.reset();
        m_promptActive = false;
    }

    void LockManager::onWindowOpen(PHLWINDOW pWindow) {
        if (!pWindow)
            return;
        const std::string cls = toLower(pWindow->metadata().appID());
        if (isClassAutoLocked(cls))
            lockWindow(pWindow);
    }

    void LockManager::onWindowDestroy(PHLWINDOWREF pWindow) {
        if (pWindow.expired())
            return;
        const auto ptr = pWindow.lock();
        if (ptr) {
            const auto key = reinterpret_cast<uintptr_t>(ptr.get());
            m_lockedWindows.erase(key);
            m_needsDiagLog.erase(key);
        }
    }

    void LockManager::onWindowClassChange(PHLWINDOW pWindow) {
        onWindowOpen(pWindow);
    }

    void LockManager::onConfigReloaded() {
        parseAutoLockClasses();
        RenderOverlay::invalidateTexture();
        if (Desktop::windowState()) {
            for (const auto& w : Desktop::windowState()->windows()) {
                onWindowOpen(w);
            }
        }
    }

    void LockManager::onTick() {
        SocketServer::instance().pollOnce();

        if (!g_pInactivityTimeout)
            return;
        const int timeoutMinutes = g_pInactivityTimeout->value();
        if (timeoutMinutes <= 0 || m_autoLockClasses.empty())
            return;

        const auto now     = std::chrono::steady_clock::now();
        const auto elapsed = std::chrono::duration_cast<std::chrono::minutes>(now - m_lastActivity);
        if (elapsed.count() < timeoutMinutes)
            return;

        m_lastActivity = now;
        if (Desktop::windowState()) {
            for (const auto& w : Desktop::windowState()->windows()) {
                if (w && w->mapped() && !isLocked(w)) {
                    const std::string cls = toLower(w->metadata().appID());
                    if (isClassAutoLocked(cls))
                        lockWindow(w);
                }
            }
        }
    }

    void LockManager::recordActivity() {
        m_lastActivity = std::chrono::steady_clock::now();
    }

    void LockManager::parseAutoLockClasses() {
        m_autoLockClasses.clear();
        if (!g_pAutoLockClasses)
            return;
        std::stringstream ss(g_pAutoLockClasses->value());
        std::string item;
        while (std::getline(ss, item, ',')) {
            const std::string cleaned = toLower(trim(item));
            if (!cleaned.empty())
                m_autoLockClasses.insert(cleaned);
        }
    }

}
