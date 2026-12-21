#include "RenderOverlay.hpp"
#include "Globals.hpp"
#include "IconResolver.hpp"

#include <hyprland/src/debug/log/Logger.hpp>
#include <hyprland/src/desktop/view/window/Window.hpp>
#include <hyprland/src/desktop/view/window/WindowMetadata.hpp>
#include <hyprland/src/desktop/view/window/WindowPresentation.hpp>
#include <hyprland/src/output/Monitor.hpp>
#include <hyprland/src/render/pass/RectPassElement.hpp>
#include <hyprland/src/render/pass/TexPassElement.hpp>

#include <cairo/cairo.h>
#include <pango/pangocairo.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace AppLock {

    namespace {
        void drawPadlock(cairo_t* cr, double cx, double topY, double size, double r, double g, double b, double a) {
            const double bodyW    = size * 0.78;
            const double bodyH    = size * 0.56;
            const double bodyX    = cx - bodyW * 0.5;
            const double bodyY    = topY + size * 0.36;
            const double radius   = std::max(2.0, size * 0.10);
            const double shackleR = bodyW * 0.30;

            cairo_set_source_rgba(cr, r, g, b, a);
            cairo_set_line_width(cr, std::max(2.0, size * 0.09));
            cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx, bodyY, shackleR, M_PI, 2.0 * M_PI);
            cairo_move_to(cr, cx - shackleR, bodyY);
            cairo_line_to(cr, cx - shackleR, bodyY + size * 0.05);
            cairo_move_to(cr, cx + shackleR, bodyY);
            cairo_line_to(cr, cx + shackleR, bodyY + size * 0.05);
            cairo_stroke(cr);

            cairo_new_sub_path(cr);
            cairo_arc(cr, bodyX + bodyW - radius, bodyY + radius, radius, -M_PI_2, 0);
            cairo_arc(cr, bodyX + bodyW - radius, bodyY + bodyH - radius, radius, 0, M_PI_2);
            cairo_arc(cr, bodyX + radius, bodyY + bodyH - radius, radius, M_PI_2, M_PI);
            cairo_arc(cr, bodyX + radius, bodyY + radius, radius, M_PI, 3 * M_PI_2);
            cairo_close_path(cr);
            cairo_fill(cr);
        }

        void drawFallbackMonogram(cairo_t* cr, double cx, double cy, double size, const std::string& appID) {
            const double r = size * 0.45;
            cairo_set_source_rgba(cr, 0.27, 0.29, 0.39, 1.0);
            cairo_arc(cr, cx, cy, r, 0, 2.0 * M_PI);
            cairo_fill(cr);

            if (!appID.empty()) {
                char letter[2] = {static_cast<char>(std::toupper(static_cast<unsigned char>(appID[0]))), '\0'};
                PangoLayout* layout        = pango_cairo_create_layout(cr);
                PangoFontDescription* desc = pango_font_description_from_string("Sans Bold");
                pango_font_description_set_absolute_size(desc, size * 0.48 * PANGO_SCALE);
                pango_layout_set_font_description(layout, desc);
                pango_font_description_free(desc);
                pango_layout_set_text(layout, letter, 1);

                int tw = 0, th = 0;
                pango_layout_get_pixel_size(layout, &tw, &th);
                cairo_set_source_rgba(cr, 0.92, 0.94, 0.98, 1.0);
                cairo_move_to(cr, cx - tw * 0.5, cy - th * 0.5);
                pango_cairo_show_layout(cr, layout);
                g_object_unref(layout);
            } else {
                drawPadlock(cr, cx, cy - size * 0.42, size * 0.84, 0.92, 0.94, 0.98, 0.95);
            }
        }
    } // namespace

    void RenderOverlay::invalidateTexture() {
        m_texCache.clear();
    }

    SP<Render::ITexture> RenderOverlay::getOrCreateOverlayTexture(const std::string& appID,
                                                                  const std::string& initialAppID,
                                                                  const std::string& text,
                                                                  int iconLogicalSize,
                                                                  float scale) {
        const int bucket = std::max(48, ((iconLogicalSize + 15) / 32) * 32);
        const std::string key = std::format("{}|{}|{}|{:.2f}", appID, bucket, text, scale);
        if (auto it = m_texCache.find(key); it != m_texCache.end())
            return it->second;

        const double s      = std::max(1.0F, scale);
        const int iconPx    = std::max(32, static_cast<int>(std::lround(bucket * s)));
        const int texW      = std::max(iconPx + static_cast<int>(48 * s), static_cast<int>(std::lround(340.0 * s)));
        const int texH      = iconPx + static_cast<int>(std::lround(84.0 * s));

        cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, texW, texH);
        if (!surface || cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
            if (surface)
                cairo_surface_destroy(surface);
            return nullptr;
        }

        cairo_t* cr = cairo_create(surface);
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

        const double cx      = texW * 0.5;
        const double iconTop = 12.0 * s;

        const std::string iconPath = IconResolver::findIconPath(appID, initialAppID);
        cairo_surface_t* iconSurf  = IconResolver::loadIconSurface(iconPath, iconPx);
        if (iconSurf) {
            cairo_set_source_surface(cr, iconSurf, cx - iconPx * 0.5, iconTop);
            cairo_paint(cr);
            cairo_surface_destroy(iconSurf);
        } else {
            drawFallbackMonogram(cr, cx, iconTop + iconPx * 0.5, iconPx, appID);
        }

        // Small padlock badge + lock text below the icon
        const double labelY   = iconTop + iconPx + 18.0 * s;
        const double badgeSz  = 16.0 * s;
        if (!text.empty()) {
            PangoLayout* layout        = pango_cairo_create_layout(cr);
            PangoFontDescription* desc = pango_font_description_from_string("Sans Bold");
            pango_font_description_set_absolute_size(desc, 14.0 * s * PANGO_SCALE);
            pango_layout_set_font_description(layout, desc);
            pango_font_description_free(desc);

            pango_layout_set_text(layout, text.c_str(), -1);
            pango_layout_set_width(layout, static_cast<int>((texW - 36.0 * s - badgeSz) * PANGO_SCALE));
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);

            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);

            const double totalW = badgeSz + 8.0 * s + tw;
            const double startX = cx - totalW * 0.5;
            drawPadlock(cr, startX + badgeSz * 0.5, labelY + (th - badgeSz) * 0.5, badgeSz, 0.92, 0.94, 0.98, 0.90);

            cairo_set_source_rgba(cr, 0.92, 0.94, 0.98, 0.95);
            cairo_move_to(cr, startX + badgeSz + 8.0 * s, labelY);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        } else {
            drawPadlock(cr, cx, labelY, badgeSz, 0.92, 0.94, 0.98, 0.90);
        }

        cairo_surface_flush(surface);
        cairo_destroy(cr);

        auto tex = g_pHyprRenderer->createTexture(surface);
        cairo_surface_destroy(surface);

        if (tex && tex->ok())
            m_texCache.emplace(key, tex);

        return tex;
    }

    void RenderOverlay::drawDebugRect(Render::CRenderContext& ctx, PHLMONITOR pMonitor) {
        if (!pMonitor)
            return;

        Render::CRenderPass* pass = ctx.m_currentPass ? ctx.m_currentPass : &ctx.m_pass;
        CRectPassElement::SRectData rectData;
        rectData.box   = CBox{100.0, 100.0, 400.0, 300.0};
        rectData.color = CHyprColor(1.0F, 0.0F, 1.0F, 1.0F);
        pass->add(makeUnique<CRectPassElement>(rectData));
    }

    void RenderOverlay::drawLockedWindow(Render::CRenderContext& ctx,
                                         PHLWINDOW pWindow,
                                         PHLMONITOR pMonitor,
                                         const Render::SWindowRenderPresentation& presentation,
                                         bool ignorePosition,
                                         bool diagLog) {
        const bool verbose = diagLog || (g_pDebug && g_pDebug->value());
        Render::CRenderPass* pass = ctx.m_currentPass ? ctx.m_currentPass : &ctx.m_pass;

        if (!pWindow || !pMonitor) {
            if (verbose)
                LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock] drawLockedWindow skipped: win={} mon={}",
                    static_cast<const void*>(pWindow.get()), static_cast<const void*>(pMonitor.get()));
            return;
        }

        // Monitor-local logical coordinates (IPassElement::boundingBox / opaqueRegion contract)
        const CBox rawBox = pWindow->getWindowMainSurfaceBox();
        CBox box          = rawBox;
        if (ignorePosition) {
            box.x = 0;
            box.y = 0;
        } else {
            box.translate(-pMonitor->m_position + presentation.workspaceOffset + presentation.floatingOffset);
        }
        box.round();

        if (box.w <= 1 || box.h <= 1) {
            if (verbose)
                LOG(Hyprutils::CLI::LOG_DEBUG, "[hypr-app-lock] drawLockedWindow empty box app='{}' raw=({:.1f},{:.1f},{:.1f}x{:.1f})",
                    pWindow->metadata().appID(), rawBox.x, rawBox.y, rawBox.w, rawBox.h);
            return;
        }

        // Force opaque presentation so fading/transparent windows never reveal underlying content.
        // Clear offsets because box has already been translated into monitor-local coordinates above.
        Render::SWindowRenderPresentation opaquePres = presentation;
        opaquePres.workspaceOffset          = {};
        opaquePres.floatingOffset           = {};
        opaquePres.workspaceOffsetAnimating = false;
        opaquePres.alpha                    = 1.0F;
        opaquePres.fadeAlpha                = 1.0F;
        opaquePres.workspaceAlpha           = 1.0F;
        opaquePres.alphaVisible             = true;

        CHyprColor bgColor(static_cast<uint64_t>(g_pLockColor ? g_pLockColor->value() : 0xFF1E1E2E));
        bgColor.a = 1.0;

        // 1. Always submit the opaque background rectangle independently of icon/text rendering
        CRectPassElement::SRectData rectData;
        rectData.box                   = box;
        rectData.color                 = bgColor;
        rectData.round                 = static_cast<int>(std::lround(pWindow->presentation().rounding()));
        rectData.roundingPower         = pWindow->presentation().roundingPower();
        rectData.workspacePresentation = opaquePres;
        pass->add(makeUnique<CRectPassElement>(rectData));

        // 2. Render centered app icon + lock text overlay (never blocks step 1)
        bool texAdded = false;
        const int iconLogicalSize = std::clamp(static_cast<int>(std::min(box.w, box.h) * 0.20), 48, 128);
        const std::string lockText = g_pLockText ? g_pLockText->value() : std::string("Locked — Press unlock keybind");
        auto tex = getOrCreateOverlayTexture(
            pWindow->metadata().appID(),
            pWindow->metadata().initialAppID(),
            lockText,
            iconLogicalSize,
            pMonitor->m_scale);

        if (tex && tex->ok()) {
            const float invScale = pMonitor->m_scale > 0.F ? (1.0F / pMonitor->m_scale) : 1.0F;
            const double logicalW = tex->m_size.x * invScale;
            const double logicalH = tex->m_size.y * invScale;
            const double drawW    = std::min(box.w * 0.9, logicalW);
            const double drawH    = std::min(box.h * 0.9, logicalH);

            CBox texBox{
                box.x + (box.w - drawW) * 0.5,
                box.y + (box.h - drawH) * 0.5,
                drawW,
                drawH,
            };
            texBox.round();

            CTexPassElement::SRenderData texData;
            texData.tex                   = tex;
            texData.box                   = texBox;
            texData.a                     = 1.0F;
            texData.overallA              = 1.0F;
            texData.workspacePresentation = opaquePres;
            pass->add(makeUnique<CTexPassElement>(std::move(texData)));
            texAdded = true;
        }

        if (verbose) {
            LOG(Hyprutils::CLI::LOG_DEBUG,
                "[hypr-app-lock] drawLockedWindow app='{}' mon='{}' scale={:.2f} rawBox=({:.1f},{:.1f},{:.1f}x{:.1f}) localBox=({:.1f},{:.1f},{:.1f}x{:.1f}) wsOff=({:.1f},{:.1f}) flOff=({:.1f},{:.1f}) m_currentPass={} passUsed={} rectAdded=true texAdded={}",
                pWindow->metadata().appID(), pMonitor->m_name, pMonitor->m_scale,
                rawBox.x, rawBox.y, rawBox.w, rawBox.h,
                box.x, box.y, box.w, box.h,
                presentation.workspaceOffset.x, presentation.workspaceOffset.y,
                presentation.floatingOffset.x, presentation.floatingOffset.y,
                static_cast<const void*>(ctx.m_currentPass), static_cast<const void*>(pass), texAdded);
        }
    }

}
