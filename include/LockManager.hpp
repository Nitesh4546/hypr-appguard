#pragma once

#include <hyprland/src/desktop/DesktopTypes.hpp>
#include <hyprland/src/helpers/signal/Signal.hpp>
#include <hyprland/src/render/Renderer.hpp>

#include <chrono>
#include <string>
#include <unordered_set>
#include <vector>

namespace AppLock {
    class LockManager {
      public:
        static LockManager& instance();

        void init();
        void shutdown();

        bool isLocked(PHLWINDOW pWindow) const;
        bool isLockedSurface(SP<CWLSurfaceResource> surf) const;
        bool isClassAutoLocked(const std::string& appClass) const;
        bool isPromptActive() const { return m_promptActive; }

        void lockWindow(PHLWINDOW pWindow);
        void unlockWindow(PHLWINDOW pWindow);
        void toggleWindow(PHLWINDOW pWindow);

        // Find window by address ("0x...") or class name, or active window if arg is empty
        PHLWINDOW resolveTargetWindow(const std::string& arg, bool preferLocked = false) const;
        std::vector<PHLWINDOW> resolveTargetWindows(const std::string& arg) const;

        bool consumeDiagLog(PHLWINDOW pWindow);

        void triggerUnlockPrompt(PHLWINDOW pWindow);
        bool verifyAndUnlock(const std::string& password, std::string& errorOut);
        void cancelUnlockPrompt();

        void onWindowOpen(PHLWINDOW pWindow);
        void onWindowDestroy(PHLWINDOWREF pWindow);
        void onWindowClassChange(PHLWINDOW pWindow);
        void onConfigReloaded();
        void onTick();
        void recordActivity();

        PHLWINDOW windowAtPoint(const Vector2D& pos) const;

      private:
        LockManager() = default;

        void parseAutoLockClasses();
        void damageAndRefresh(PHLWINDOW pWindow);
        void focusFallbackWindow(PHLWINDOW excluded);

        std::unordered_set<uintptr_t>   m_lockedWindows;
        std::unordered_set<uintptr_t>   m_needsDiagLog;
        std::unordered_set<std::string> m_autoLockClasses;

        PHLWINDOWREF                    m_pendingUnlockWindow;
        std::chrono::steady_clock::time_point m_lastActivity = std::chrono::steady_clock::now();

        bool                            m_promptActive = false;
        CHyprSignalListener             m_tickListener;
    };
}
