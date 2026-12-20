#include "IconResolver.hpp"

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <librsvg/rsvg.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace AppLock {

    namespace {
        std::string toLower(std::string s) {
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
            return s;
        }

        std::string trim(const std::string& s) {
            size_t start = 0;
            while (start < s.size() && (s[start] == ' ' || s[start] == '\t' || s[start] == '\r' || s[start] == '\n'))
                ++start;
            size_t end = s.size();
            while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r' || s[end - 1] == '\n'))
                --end;
            return s.substr(start, end - start);
        }

        bool fileExists(const fs::path& p) {
            std::error_code ec;
            return fs::is_regular_file(p, ec);
        }

        std::vector<fs::path> desktopDirs() {
            std::vector<fs::path> dirs;
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') {
                dirs.emplace_back(fs::path(home) / ".local/share/applications");
                dirs.emplace_back(fs::path(home) / ".local/share/flatpak/exports/share/applications");
            }
            dirs.emplace_back("/var/lib/flatpak/exports/share/applications");
            dirs.emplace_back("/usr/local/share/applications");
            dirs.emplace_back("/usr/share/applications");
            return dirs;
        }

        struct DesktopEntry {
            std::string icon;
            std::string startupWMClass;
        };

        DesktopEntry parseDesktopFile(const fs::path& path) {
            DesktopEntry entry;
            std::ifstream in(path);
            if (!in.is_open())
                return entry;

            bool inMainSection = false;
            std::string line;
            while (std::getline(in, line)) {
                const std::string t = trim(line);
                if (t.empty() || t[0] == '#')
                    continue;
                if (t[0] == '[') {
                    inMainSection = (t == "[Desktop Entry]");
                    continue;
                }
                if (!inMainSection)
                    continue;
                const auto eq = t.find('=');
                if (eq == std::string::npos)
                    continue;
                const std::string key = trim(t.substr(0, eq));
                const std::string val = trim(t.substr(eq + 1));
                if (key == "Icon" && entry.icon.empty())
                    entry.icon = val;
                else if (key == "StartupWMClass" && entry.startupWMClass.empty())
                    entry.startupWMClass = val;
            }
            return entry;
        }

        std::string findIconNameFromDesktop(const std::string& appID, const std::string& initialAppID) {
            std::vector<std::string> candidates;
            if (!appID.empty())
                candidates.push_back(toLower(appID));
            if (!initialAppID.empty() && toLower(initialAppID) != toLower(appID))
                candidates.push_back(toLower(initialAppID));

            if (candidates.empty())
                return "";

            // 1. Direct filename match: <id>.desktop
            for (const auto& dir : desktopDirs()) {
                std::error_code ec;
                if (!fs::is_directory(dir, ec))
                    continue;
                for (const auto& cand : candidates) {
                    const fs::path exact = dir / (cand + ".desktop");
                    if (fileExists(exact)) {
                        auto e = parseDesktopFile(exact);
                        if (!e.icon.empty())
                            return e.icon;
                    }
                }
            }

            // 2. Scan .desktop files for StartupWMClass or reverse-DNS suffix match
            for (const auto& dir : desktopDirs()) {
                std::error_code ec;
                if (!fs::is_directory(dir, ec))
                    continue;
                for (const auto& it : fs::directory_iterator(dir, ec)) {
                    if (ec || !it.is_regular_file() || it.path().extension() != ".desktop")
                        continue;
                    const std::string stem = toLower(it.path().stem().string());
                    auto e                 = parseDesktopFile(it.path());
                    if (e.icon.empty())
                        continue;

                    const std::string wmClass = toLower(e.startupWMClass);
                    for (const auto& cand : candidates) {
                        if (stem == cand || wmClass == cand || stem.ends_with("." + cand))
                            return e.icon;
                    }
                }
            }

            return appID; // Fall back to using appID directly as icon name
        }

        std::string readCurrentGtkIconTheme() {
            const char* home = std::getenv("HOME");
            if (!home || home[0] == '\0')
                return "";
            for (const char* sub : {".config/gtk-4.0/settings.ini", ".config/gtk-3.0/settings.ini"}) {
                std::ifstream in(fs::path(home) / sub);
                if (!in.is_open())
                    continue;
                std::string line;
                while (std::getline(in, line)) {
                    const std::string t = trim(line);
                    if (t.starts_with("gtk-icon-theme-name")) {
                        const auto eq = t.find('=');
                        if (eq != std::string::npos)
                            return trim(t.substr(eq + 1));
                    }
                }
            }
            return "";
        }

        std::vector<fs::path> iconBaseDirs() {
            std::vector<fs::path> dirs;
            const char* home = std::getenv("HOME");
            if (home && home[0] != '\0') {
                dirs.emplace_back(fs::path(home) / ".local/share/icons");
                dirs.emplace_back(fs::path(home) / ".icons");
                dirs.emplace_back(fs::path(home) / ".local/share/flatpak/exports/share/icons");
            }
            dirs.emplace_back("/var/lib/flatpak/exports/share/icons");
            dirs.emplace_back("/usr/local/share/icons");
            dirs.emplace_back("/usr/share/icons");
            return dirs;
        }

        std::string searchTheme(const fs::path& themeDir, const std::string& iconName) {
            static const std::vector<std::string> subdirs = {
                "scalable/apps",
                "scalable/categories",
                "512x512/apps",
                "256x256/apps",
                "128x128/apps",
                "96x96/apps",
                "64x64/apps",
                "48x48/apps",
                "32x32/apps",
                "apps/scalable",
                "apps/128",
                "apps/64",
                "apps/48",
            };
            static const std::vector<std::string> exts = {".svg", ".png", ".xpm"};

            for (const auto& sub : subdirs) {
                for (const auto& ext : exts) {
                    const fs::path p = themeDir / sub / (iconName + ext);
                    if (fileExists(p))
                        return p.string();
                }
            }
            return "";
        }
    } // namespace

    std::string IconResolver::findIconPath(const std::string& appID, const std::string& initialAppID) {
        const std::string iconName = findIconNameFromDesktop(appID, initialAppID);
        if (iconName.empty())
            return "";

        if (iconName[0] == '/') {
            if (fileExists(iconName))
                return iconName;
            return "";
        }

        std::vector<std::string> themes;
        const std::string currentTheme = readCurrentGtkIconTheme();
        if (!currentTheme.empty())
            themes.push_back(currentTheme);
        for (const char* t : {"hicolor", "Adwaita", "breeze", "Papirus"}) {
            if (std::find(themes.begin(), themes.end(), t) == themes.end())
                themes.emplace_back(t);
        }

        const auto bases = iconBaseDirs();
        for (const auto& theme : themes) {
            for (const auto& base : bases) {
                const fs::path themeDir = base / theme;
                std::error_code ec;
                if (!fs::is_directory(themeDir, ec))
                    continue;
                const std::string found = searchTheme(themeDir, iconName);
                if (!found.empty())
                    return found;
            }
        }

        // Check /usr/share/pixmaps
        for (const char* ext : {".svg", ".png", ".xpm", ""}) {
            const fs::path p = fs::path("/usr/share/pixmaps") / (iconName + ext);
            if (fileExists(p))
                return p.string();
        }

        return "";
    }

    cairo_surface_t* IconResolver::loadIconSurface(const std::string& path, int pxSize) {
        if (path.empty() || pxSize <= 0)
            return nullptr;

        cairo_surface_t* out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pxSize, pxSize);
        if (!out || cairo_surface_status(out) != CAIRO_STATUS_SUCCESS) {
            if (out)
                cairo_surface_destroy(out);
            return nullptr;
        }

        cairo_t* cr = cairo_create(out);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0, 0, 0, 0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

        bool loaded = false;
        const std::string lowerPath = toLower(path);

        if (lowerPath.ends_with(".svg") || lowerPath.ends_with(".svgz")) {
            GError* err     = nullptr;
            RsvgHandle* svg = rsvg_handle_new_from_file(path.c_str(), &err);
            if (svg) {
                RsvgRectangle viewport{0.0, 0.0, static_cast<double>(pxSize), static_cast<double>(pxSize)};
                if (rsvg_handle_render_document(svg, cr, &viewport, &err))
                    loaded = true;
                g_object_unref(svg);
            }
            if (err)
                g_error_free(err);
        } else {
            GError* err        = nullptr;
            GdkPixbuf* pixbuf  = gdk_pixbuf_new_from_file_at_scale(path.c_str(), pxSize, pxSize, TRUE, &err);
            if (pixbuf) {
                const int pw = gdk_pixbuf_get_width(pixbuf);
                const int ph = gdk_pixbuf_get_height(pixbuf);
                const int channels = gdk_pixbuf_get_n_channels(pixbuf);
                const int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
                const guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);

                cairo_surface_t* img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
                unsigned char* dst   = cairo_image_surface_get_data(img);
                const int dstStride  = cairo_image_surface_get_stride(img);

                for (int y = 0; y < ph; ++y) {
                    const guchar* sRow = pixels + y * rowstride;
                    uint32_t* dRow     = reinterpret_cast<uint32_t*>(dst + y * dstStride);
                    for (int x = 0; x < pw; ++x) {
                        const uint8_t r = sRow[x * channels + 0];
                        const uint8_t g = sRow[x * channels + 1];
                        const uint8_t b = sRow[x * channels + 2];
                        const uint8_t a = (channels >= 4) ? sRow[x * channels + 3] : 255;
                        // Premultiply alpha for CAIRO_FORMAT_ARGB32 (little-endian BGRA)
                        const uint8_t pr = static_cast<uint8_t>((r * a + 127) / 255);
                        const uint8_t pg = static_cast<uint8_t>((g * a + 127) / 255);
                        const uint8_t pb = static_cast<uint8_t>((b * a + 127) / 255);
                        dRow[x]          = (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(pr) << 16) |
                                           (static_cast<uint32_t>(pg) << 8) | static_cast<uint32_t>(pb);
                    }
                }
                cairo_surface_mark_dirty(img);
                cairo_set_source_surface(cr, img, (pxSize - pw) * 0.5, (pxSize - ph) * 0.5);
                cairo_paint(cr);
                cairo_surface_destroy(img);
                g_object_unref(pixbuf);
                loaded = true;
            }
            if (err)
                g_error_free(err);
        }

        cairo_destroy(cr);

        if (!loaded) {
            cairo_surface_destroy(out);
            return nullptr;
        }

        cairo_surface_flush(out);
        return out;
    }

}
