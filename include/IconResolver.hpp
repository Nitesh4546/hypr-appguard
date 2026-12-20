#pragma once

#include <cairo/cairo.h>
#include <string>

namespace AppLock {
    class IconResolver {
      public:
        // Resolves an application's icon path from .desktop files and icon themes.
        // Returns empty string if no icon could be found.
        static std::string findIconPath(const std::string& appID, const std::string& initialAppID = "");

        // Renders an SVG or PNG file into an ARGB32 cairo surface of size (pxSize x pxSize).
        // Caller owns the returned cairo_surface_t* (may return nullptr on failure).
        static cairo_surface_t* loadIconSurface(const std::string& path, int pxSize);
    };
}
