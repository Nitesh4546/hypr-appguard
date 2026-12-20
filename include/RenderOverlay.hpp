#pragma once

#include <hyprland/src/render/Renderer.hpp>
#include <hyprland/src/render/Texture.hpp>
#include <hyprland/src/desktop/DesktopTypes.hpp>

#include <string>
#include <unordered_map>

namespace AppLock {
    class RenderOverlay {
      public:
        static void drawLockedWindow(Render::CRenderContext& ctx,
                                     PHLWINDOW pWindow,
                                     PHLMONITOR pMonitor,
                                     const Render::SWindowRenderPresentation& presentation,
                                     bool ignorePosition,
                                     bool diagLog = false);

        static void drawDebugRect(Render::CRenderContext& ctx, PHLMONITOR pMonitor);

        static void invalidateTexture();

      private:
        static SP<Render::ITexture> getOrCreateOverlayTexture(const std::string& appID,
                                                              const std::string& initialAppID,
                                                              const std::string& text,
                                                              int iconLogicalSize,
                                                              float scale);

        static inline std::unordered_map<std::string, SP<Render::ITexture>> m_texCache;
    };
}
