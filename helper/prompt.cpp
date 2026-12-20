#include <wayland-client.h>
#define namespace wl_namespace
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#undef namespace

#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <xkbcommon/xkbcommon.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {

    struct OutputInfo {
        wl_output*  output = nullptr;
        uint32_t    name   = 0;
        std::string outputName;
    };

    struct PromptState {
        wl_display*           display    = nullptr;
        wl_registry*          registry   = nullptr;
        wl_compositor*        compositor = nullptr;
        wl_shm*               shm        = nullptr;
        wl_seat*              seat       = nullptr;
        wl_keyboard*          keyboard   = nullptr;
        zwlr_layer_shell_v1*  layerShell = nullptr;

        wl_surface*           surface      = nullptr;
        zwlr_layer_surface_v1* layerSurface = nullptr;

        xkb_context*          xkbCtx    = nullptr;
        xkb_keymap*           xkbKeymap = nullptr;
        xkb_state*            xkbState  = nullptr;

        std::vector<OutputInfo> outputs;
        std::string             targetOutput;
        std::string             socketPath;
        std::string             windowTitle = "Locked Window";

        uint32_t width      = 420;
        uint32_t height     = 210;
        bool     hasPos     = false;
        int      posX       = 0;
        int      posY       = 0;
        bool     configured = false;
        bool     running    = true;
        bool     dirty      = true;

        std::string password;
        std::string statusMsg;
        bool        isError = false;
    };

    int createShmFile(size_t size) {
        int fd = memfd_create("applock-prompt-shm", MFD_CLOEXEC);
        if (fd < 0)
            return -1;
        if (ftruncate(fd, static_cast<off_t>(size)) < 0) {
            close(fd);
            return -1;
        }
        return fd;
    }

    std::string sendSocketCommand(const std::string& socketPath, const std::string& cmd) {
        if (socketPath.empty())
            return "ERR No socket path";

        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return "ERR Failed to create socket";

        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (socketPath.size() >= sizeof(addr.sun_path)) {
            close(fd);
            return "ERR Socket path too long";
        }
        std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);

        if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            close(fd);
            return "ERR Could not connect to Hyprland plugin";
        }

        const std::string payload = cmd + "\n";
        (void)send(fd, payload.data(), payload.size(), MSG_NOSIGNAL);

        std::string resp;
        char buf[512];
        const ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
        if (n > 0) {
            buf[n] = '\0';
            resp   = buf;
        }
        close(fd);

        while (!resp.empty() && (resp.back() == '\n' || resp.back() == '\r'))
            resp.pop_back();
        return resp;
    }

    void drawRoundedRect(cairo_t* cr, double x, double y, double w, double h, double r) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
        cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
        cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
        cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
        cairo_close_path(cr);
    }

    void renderFrame(PromptState* st) {
        if (!st->configured || !st->shm || !st->surface)
            return;

        const uint32_t w      = st->width;
        const uint32_t h      = st->height;
        const uint32_t stride = w * 4;
        const size_t   size   = static_cast<size_t>(stride) * h;

        int fd = createShmFile(size);
        if (fd < 0)
            return;

        void* data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return;
        }

        cairo_surface_t* cairoSurf = cairo_image_surface_create_for_data(
            static_cast<unsigned char*>(data), CAIRO_FORMAT_ARGB32, static_cast<int>(w), static_cast<int>(h), static_cast<int>(stride));
        cairo_t* cr = cairo_create(cairoSurf);

        // Clear transparent
        cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.0);
        cairo_paint(cr);
        cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

        // Card background
        drawRoundedRect(cr, 2, 2, w - 4, h - 4, 14);
        cairo_set_source_rgba(cr, 0.118, 0.118, 0.180, 0.96);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.537, 0.706, 0.980, 0.75);
        cairo_set_line_width(cr, 2.0);
        cairo_stroke(cr);

        // Title
        {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            PangoFontDescription* desc = pango_font_description_from_string("Sans Bold 13");
            pango_layout_set_font_description(layout, desc);
            pango_font_description_free(desc);

            const std::string header = "Unlock " + st->windowTitle;
            pango_layout_set_text(layout, header.c_str(), -1);
            pango_layout_set_width(layout, static_cast<int>((w - 48) * PANGO_SCALE));
            pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);
            pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);

            cairo_set_source_rgba(cr, 0.804, 0.839, 0.957, 1.0);
            cairo_move_to(cr, 24, 24);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        }

        // Password box
        const double boxX = 32;
        const double boxY = 72;
        const double boxW = w - 64;
        const double boxH = 44;
        drawRoundedRect(cr, boxX, boxY, boxW, boxH, 8);
        cairo_set_source_rgba(cr, 0.067, 0.067, 0.106, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, st->isError ? 0.953 : 0.455, st->isError ? 0.545 : 0.780, st->isError ? 0.659 : 0.925, 0.85);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);

        // Masked dots
        {
            std::string dots;
            const size_t dotCount = std::min<size_t>(st->password.size(), 32);
            for (size_t i = 0; i < dotCount; ++i)
                dots += "\xE2\x80\xA2"; // UTF-8 bullet

            PangoLayout* layout = pango_cairo_create_layout(cr);
            PangoFontDescription* desc = pango_font_description_from_string("Sans 16");
            pango_layout_set_font_description(layout, desc);
            pango_font_description_free(desc);

            if (dots.empty()) {
                pango_layout_set_text(layout, "Enter password...", -1);
                cairo_set_source_rgba(cr, 0.424, 0.439, 0.525, 0.8);
            } else {
                pango_layout_set_text(layout, dots.c_str(), -1);
                cairo_set_source_rgba(cr, 0.804, 0.839, 0.957, 1.0);
            }

            int tw = 0, th = 0;
            pango_layout_get_pixel_size(layout, &tw, &th);
            cairo_move_to(cr, boxX + 14, boxY + (boxH - th) * 0.5);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        }

        // Status / hint message
        {
            PangoLayout* layout = pango_cairo_create_layout(cr);
            PangoFontDescription* desc = pango_font_description_from_string("Sans 10");
            pango_layout_set_font_description(layout, desc);
            pango_font_description_free(desc);

            const std::string msg = st->statusMsg.empty() ? "Press Enter to unlock  •  Esc to cancel" : st->statusMsg;
            pango_layout_set_text(layout, msg.c_str(), -1);
            pango_layout_set_width(layout, static_cast<int>((w - 48) * PANGO_SCALE));
            pango_layout_set_alignment(layout, PANGO_ALIGN_CENTER);

            if (st->isError)
                cairo_set_source_rgba(cr, 0.953, 0.545, 0.659, 1.0);
            else
                cairo_set_source_rgba(cr, 0.651, 0.678, 0.784, 0.9);

            cairo_move_to(cr, 24, 140);
            pango_cairo_show_layout(cr, layout);
            g_object_unref(layout);
        }

        cairo_destroy(cr);
        cairo_surface_destroy(cairoSurf);

        wl_shm_pool* pool   = wl_shm_create_pool(st->shm, fd, static_cast<int32_t>(size));
        wl_buffer*   buffer = wl_shm_pool_create_buffer(pool, 0, static_cast<int32_t>(w), static_cast<int32_t>(h), static_cast<int32_t>(stride), WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        munmap(data, size);
        close(fd);

        wl_surface_attach(st->surface, buffer, 0, 0);
        wl_surface_damage_buffer(st->surface, 0, 0, static_cast<int32_t>(w), static_cast<int32_t>(h));
        wl_surface_commit(st->surface);
        wl_buffer_destroy(buffer);

        st->dirty = false;
    }

    void handleSubmit(PromptState* st) {
        if (st->password.empty()) {
            st->statusMsg = "Please enter a password";
            st->isError   = true;
            st->dirty     = true;
            return;
        }

        const std::string resp = sendSocketCommand(st->socketPath, "UNLOCK " + st->password);
        std::fill(st->password.begin(), st->password.end(), '\0');
        st->password.clear();

        if (resp == "OK") {
            st->running = false;
        } else if (resp.starts_with("ERR ")) {
            st->statusMsg = resp.substr(4);
            st->isError   = true;
            st->dirty     = true;
        } else {
            st->statusMsg = resp.empty() ? "Authentication failed" : resp;
            st->isError   = true;
            st->dirty     = true;
        }
    }

    void layerSurfaceConfigure(void* data, zwlr_layer_surface_v1* ls, uint32_t serial, uint32_t w, uint32_t h) {
        auto* st = static_cast<PromptState*>(data);
        zwlr_layer_surface_v1_ack_configure(ls, serial);
        if (w > 0)
            st->width = w;
        if (h > 0)
            st->height = h;
        st->configured = true;
        st->dirty      = true;
    }

    void layerSurfaceClosed(void* data, zwlr_layer_surface_v1*) {
        auto* st = static_cast<PromptState*>(data);
        sendSocketCommand(st->socketPath, "CANCEL");
        st->running = false;
    }

    const zwlr_layer_surface_v1_listener kLayerSurfaceListener = {
        .configure = layerSurfaceConfigure,
        .closed    = layerSurfaceClosed,
    };

    void keyboardKeymap(void* data, wl_keyboard*, uint32_t format, int32_t fd, uint32_t size) {
        auto* st = static_cast<PromptState*>(data);
        if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
            close(fd);
            return;
        }
        char* mapStr = static_cast<char*>(mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0));
        if (mapStr != MAP_FAILED) {
            if (st->xkbState)
                xkb_state_unref(st->xkbState);
            if (st->xkbKeymap)
                xkb_keymap_unref(st->xkbKeymap);
            st->xkbKeymap = xkb_keymap_new_from_string(st->xkbCtx, mapStr, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (st->xkbKeymap)
                st->xkbState = xkb_state_new(st->xkbKeymap);
            munmap(mapStr, size);
        }
        close(fd);
    }

    void keyboardEnter(void*, wl_keyboard*, uint32_t, wl_surface*, wl_array*) {}
    void keyboardLeave(void*, wl_keyboard*, uint32_t, wl_surface*) {}

    void keyboardKey(void* data, wl_keyboard*, uint32_t, uint32_t, uint32_t key, uint32_t state) {
        auto* st = static_cast<PromptState*>(data);
        if (state != WL_KEYBOARD_KEY_STATE_PRESSED || !st->xkbState)
            return;

        const xkb_keycode_t keycode = key + 8;
        const xkb_keysym_t  sym     = xkb_state_key_get_one_sym(st->xkbState, keycode);

        if (sym == XKB_KEY_Escape) {
            sendSocketCommand(st->socketPath, "CANCEL");
            std::fill(st->password.begin(), st->password.end(), '\0');
            st->password.clear();
            st->running = false;
            return;
        }

        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            handleSubmit(st);
            return;
        }

        if (sym == XKB_KEY_BackSpace) {
            if (!st->password.empty()) {
                // Pop last UTF-8 character
                while (!st->password.empty() && (static_cast<unsigned char>(st->password.back()) & 0xC0) == 0x80)
                    st->password.pop_back();
                if (!st->password.empty())
                    st->password.pop_back();
                st->dirty = true;
            }
            return;
        }

        char buf[32];
        const int len = xkb_state_key_get_utf8(st->xkbState, keycode, buf, sizeof(buf));
        if (len > 0 && static_cast<unsigned char>(buf[0]) >= 0x20) {
            st->password.append(buf, static_cast<size_t>(len));
            st->isError = false;
            st->statusMsg.clear();
            st->dirty = true;
        }
    }

    void keyboardModifiers(void* data, wl_keyboard*, uint32_t, uint32_t modsDepressed, uint32_t modsLatched, uint32_t modsLocked, uint32_t group) {
        auto* st = static_cast<PromptState*>(data);
        if (st->xkbState)
            xkb_state_update_mask(st->xkbState, modsDepressed, modsLatched, modsLocked, 0, 0, group);
    }

    void keyboardRepeatInfo(void*, wl_keyboard*, int32_t, int32_t) {}

    const wl_keyboard_listener kKeyboardListener = {
        .keymap      = keyboardKeymap,
        .enter       = keyboardEnter,
        .leave       = keyboardLeave,
        .key         = keyboardKey,
        .modifiers   = keyboardModifiers,
        .repeat_info = keyboardRepeatInfo,
    };

    void seatCapabilities(void* data, wl_seat* seat, uint32_t caps) {
        auto* st = static_cast<PromptState*>(data);
        if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !st->keyboard) {
            st->keyboard = wl_seat_get_keyboard(seat);
            wl_keyboard_add_listener(st->keyboard, &kKeyboardListener, st);
        }
    }

    void seatName(void*, wl_seat*, const char*) {}

    const wl_seat_listener kSeatListener = {
        .capabilities = seatCapabilities,
        .name         = seatName,
    };

    void outputGeometry(void*, wl_output*, int32_t, int32_t, int32_t, int32_t, int32_t, const char*, const char*, int32_t) {}
    void outputMode(void*, wl_output*, uint32_t, int32_t, int32_t, int32_t) {}
    void outputDone(void*, wl_output*) {}
    void outputScale(void*, wl_output*, int32_t) {}
    void outputName(void* data, wl_output*, const char* name) {
        auto* info = static_cast<OutputInfo*>(data);
        if (name)
            info->outputName = name;
    }
    void outputDescription(void*, wl_output*, const char*) {}

    const wl_output_listener kOutputListener = {
        .geometry    = outputGeometry,
        .mode        = outputMode,
        .done        = outputDone,
        .scale       = outputScale,
        .name        = outputName,
        .description = outputDescription,
    };

    void registryGlobal(void* data, wl_registry* reg, uint32_t name, const char* interface, uint32_t version) {
        auto* st = static_cast<PromptState*>(data);
        if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
            st->compositor = static_cast<wl_compositor*>(wl_registry_bind(reg, name, &wl_compositor_interface, std::min<uint32_t>(version, 4)));
        } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
            st->shm = static_cast<wl_shm*>(wl_registry_bind(reg, name, &wl_shm_interface, 1));
        } else if (std::strcmp(interface, wl_seat_interface.name) == 0) {
            st->seat = static_cast<wl_seat*>(wl_registry_bind(reg, name, &wl_seat_interface, std::min<uint32_t>(version, 5)));
            wl_seat_add_listener(st->seat, &kSeatListener, st);
        } else if (std::strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
            st->layerShell = static_cast<zwlr_layer_shell_v1*>(wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, std::min<uint32_t>(version, 4)));
        } else if (std::strcmp(interface, wl_output_interface.name) == 0) {
            OutputInfo info;
            info.name   = name;
            info.output = static_cast<wl_output*>(wl_registry_bind(reg, name, &wl_output_interface, std::min<uint32_t>(version, 4)));
            st->outputs.push_back(info);
            wl_output_add_listener(st->outputs.back().output, &kOutputListener, &st->outputs.back());
        }
    }

    void registryGlobalRemove(void*, wl_registry*, uint32_t) {}

    const wl_registry_listener kRegistryListener = {
        .global        = registryGlobal,
        .global_remove = registryGlobalRemove,
    };

} // namespace

int main(int argc, char* argv[]) {
    PromptState st;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--socket" && i + 1 < argc) {
            st.socketPath = argv[++i];
        } else if (arg == "--title" && i + 1 < argc) {
            st.windowTitle = argv[++i];
        } else if (arg == "--output" && i + 1 < argc) {
            st.targetOutput = argv[++i];
        } else if (arg == "--x" && i + 1 < argc) {
            st.posX   = std::stoi(argv[++i]);
            st.hasPos = true;
        } else if (arg == "--y" && i + 1 < argc) {
            st.posY   = std::stoi(argv[++i]);
            st.hasPos = true;
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: applock-prompt --socket <path> [--title <name>] [--output <name>] [--x <cx>] [--y <cy>]\n";
            return 0;
        }
    }

    st.xkbCtx  = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    st.display = wl_display_connect(nullptr);
    if (!st.display) {
        std::cerr << "Failed to connect to Wayland display\n";
        return 1;
    }

    st.registry = wl_display_get_registry(st.display);
    wl_registry_add_listener(st.registry, &kRegistryListener, &st);
    wl_display_roundtrip(st.display);
    wl_display_roundtrip(st.display); // Ensure wl_output::name events arrive

    if (!st.compositor || !st.shm || !st.layerShell) {
        std::cerr << "Missing required Wayland globals (compositor, shm, or zwlr_layer_shell_v1)\n";
        return 1;
    }

    wl_output* chosenOutput = nullptr;
    if (!st.targetOutput.empty()) {
        for (const auto& out : st.outputs) {
            if (out.outputName == st.targetOutput) {
                chosenOutput = out.output;
                break;
            }
        }
    }

    st.surface = wl_compositor_create_surface(st.compositor);
    st.layerSurface = zwlr_layer_shell_v1_get_layer_surface(
        st.layerShell, st.surface, chosenOutput, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "hypr-app-lock-prompt");

    zwlr_layer_surface_v1_set_size(st.layerSurface, st.width, st.height);
    if (st.hasPos) {
        const int left = std::max(0, st.posX - static_cast<int>(st.width / 2));
        const int top  = std::max(0, st.posY - static_cast<int>(st.height / 2));
        zwlr_layer_surface_v1_set_anchor(st.layerSurface, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
        zwlr_layer_surface_v1_set_margin(st.layerSurface, top, 0, 0, left);
    } else {
        zwlr_layer_surface_v1_set_anchor(st.layerSurface, 0); // Centered on monitor
    }
    zwlr_layer_surface_v1_set_keyboard_interactivity(st.layerSurface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    zwlr_layer_surface_v1_add_listener(st.layerSurface, &kLayerSurfaceListener, &st);
    wl_surface_commit(st.surface);

    while (st.running && wl_display_dispatch(st.display) != -1) {
        if (st.configured && st.dirty)
            renderFrame(&st);
    }

    if (st.layerSurface)
        zwlr_layer_surface_v1_destroy(st.layerSurface);
    if (st.surface)
        wl_surface_destroy(st.surface);
    if (st.keyboard)
        wl_keyboard_destroy(st.keyboard);
    if (st.seat)
        wl_seat_destroy(st.seat);
    if (st.layerShell)
        zwlr_layer_shell_v1_destroy(st.layerShell);
    if (st.shm)
        wl_shm_destroy(st.shm);
    if (st.compositor)
        wl_compositor_destroy(st.compositor);
    if (st.registry)
        wl_registry_destroy(st.registry);
    if (st.xkbState)
        xkb_state_unref(st.xkbState);
    if (st.xkbKeymap)
        xkb_keymap_unref(st.xkbKeymap);
    if (st.xkbCtx)
        xkb_context_unref(st.xkbCtx);
    wl_display_disconnect(st.display);

    return 0;
}
