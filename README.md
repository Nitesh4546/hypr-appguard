# hypr-appguard

A **Hyprland** plugin that locks individual application windows behind a password. While a window is locked, its real surface is never composited or rendered—not during workspace transitions, animations, special workspaces, or screenshots/screencopy—and all keyboard, mouse, touch, tablet, and focus events sent to it are blocked.

Targeted at **Hyprland 0.57.2**.

## Demo

All demonstrations below were recorded in **workspace 9** using **Kate** (text editor), **kitty** (terminal), and **Virtual Machine Manager**.

<video src="docs/demo.mp4" width="1920" height="1080" controls muted></video>

*(If your browser or viewer does not render inline video tags, open [docs/demo.mp4](docs/demo.mp4) directly.)*

## Screenshots

| All Applications Unlocked | Kate Locked |
| --- | --- |
| ![All three apps unlocked on workspace 9](docs/01-unlocked.png) | ![Kate locked with opaque overlay and app icon](docs/02-kate-locked.png) |

| Kate & Terminal Locked | All Three Applications Locked |
| --- | --- |
| ![Kate and kitty terminal locked on workspace 9](docs/03-kate-terminal-locked.png) | ![Kate, kitty terminal, and Virtual Machine Manager all locked](docs/04-all-locked.png) |

### Unlock Prompt Overlay

![Password unlock prompt centered over locked Kate window](docs/05-unlock-prompt.png)

## Features

- **Opaque Render Replacement**: Hooks `Render::IHyprRenderer::renderWindow` so locked windows draw only an opaque colored rectangle, the resolved application icon (from `.desktop` files and icon themes via `librsvg` / `gdk-pixbuf`, with a monogram/padlock fallback), and `lock_text`.
- **Click-to-Unlock**: Left-clicking or touching any locked window blocks the event from reaching the underlying app and opens the password prompt centered over that window.
- **Focus & Input Isolation**: Hooks `CFocusState::fullWindowFocus`, `CFocusState::rawWindowFocus`, `CSeatManager::setKeyboardFocus`, and `CSeatManager::setPointerFocus`, and cancels mouse, scroll, keyboard, touch, and tablet input events targeting locked windows.
- **Dispatchers & Lua API**:
  - `applock:lock [address|class]` / `hl.plugin.applock.lock(arg?)` — locks the active window (no argument) or windows matching a class/address.
  - `applock:unlock [address|class]` / `hl.plugin.applock.unlock(arg?)` — opens the password prompt for the hovered, active, or matching locked window.
  - `applock:toggle [address|class]` / `hl.plugin.applock.toggle(arg?)` — locks an unlocked window or prompts to unlock a locked window.
  - `applock:debugrect` / `hl.plugin.applock.debugrect()` — toggles a bright magenta `400×300` diagnostic rectangle at `(100, 100)`.
- **Auto-Lock & Inactivity Timeout**: Automatically locks windows matching `plugin:applock:auto_lock_classes` when opened, and optionally re-locks them after `plugin:applock:inactivity_timeout` minutes of inactivity.
- **Argon2id Authentication**: Stores only a salted Argon2id hash (`libsodium`) in `~/.config/hypr/applock.conf` with `0600` permissions and exponential rate limiting after 3 failed attempts.
- **Swappable Wayland Layer-Shell Prompt**: `applock-prompt` uses `wlr-layer-shell-unstable-v1` + `pangocairo` and communicates over a `0600` Unix domain socket. You can replace it with any custom prompt (e.g., Quickshell) via `plugin:applock:prompt_binary`.

## Dependencies

- Hyprland headers (`0.57.x`)
- `libsodium`
- `pangocairo` (Pango + Cairo)
- `librsvg-2.0`, `gdk-pixbuf-2.0`
- `wayland-client`, `wayland-protocols`, `wayland-scanner`
- `xkbcommon`
- C++23 compiler (`g++` or `clang++`)

## Installation

Choose one of the two methods below.

### Option 1: Build and install manually

```bash
make clean && make all
make install PREFIX="$HOME/.local"   # installs applock-setpass and applock-prompt to ~/.local/bin
install -Dm755 hypr-appguard.so "$HOME/.local/lib/hypr-appguard/hypr-appguard.so"
```

You can also build with CMake:

```bash
cmake -B build-cmake && cmake --build build-cmake -j
```

### Option 2: Install via `hyprpm`

```bash
hyprpm add https://github.com/Nitesh4546/hypr-appguard
hyprpm enable hypr-appguard
hyprpm reload
```

> `hyprpm` builds and manages only `hypr-appguard.so`. Install `applock-setpass` and `applock-prompt` separately with `make install PREFIX="$HOME/.local"` (or point `plugin:applock:prompt_binary` to your own helper).

### Set your lock password

```bash
~/.local/bin/applock-setpass
```

This writes a salted Argon2id hash to `~/.config/hypr/applock.conf` (`0600`). Run it again any time to change your password.

## Configuration (`~/.config/hypr/hyprland.lua`)

Hyprland 0.57+ uses Lua configuration (`~/.config/hypr/hyprland.lua`).

```lua
-- Load plugin at startup
hl.on("hyprland.start", function()
    hl.exec_cmd("hyprctl plugin load $HOME/.local/lib/hypr-appguard/hypr-appguard.so")
end)

-- Keybinds (click any locked window to unlock it)
hl.bind("SUPER + P", function() hl.plugin.applock.lock() end)
hl.bind("SUPER + SHIFT + P", function() hl.plugin.applock.unlock() end)
hl.bind("SUPER + CTRL + P", function() hl.plugin.applock.toggle() end)

-- Lock all windows matching a class
hl.bind("SUPER + ALT + F", function() hl.plugin.applock.lock("firefox") end)
```

When the plugin is loaded synchronously (for example via `hyprpm`), you can configure options inside `hl.config`:

```lua
hl.config({
    plugin = {
        applock = {
            lock_color         = 0xFF1E1E2E,
            lock_text          = "Locked — Click to unlock",
            auto_lock_classes  = "firefox,discord",
            inactivity_timeout = 10,
            prompt_binary      = "applock-prompt",
            debug              = false,
        },
    },
})
```

### Options Reference

| Option | Type | Default | Description |
| --- | --- | --- | --- |
| `plugin:applock:lock_color` | color | `0xFF1E1E2E` | Opaque background color for locked windows |
| `plugin:applock:lock_text` | string | `Locked — Click to unlock` | Label drawn below the app icon |
| `plugin:applock:auto_lock_classes` | string | `""` | Comma-separated window classes (`app_id`) to lock automatically |
| `plugin:applock:inactivity_timeout` | int | `0` | Minutes of inactivity before auto-locking unlocked `auto_lock_classes` windows (`0` = disabled) |
| `plugin:applock:prompt_binary` | string | `applock-prompt` | Path or binary name for the layer-shell prompt helper |
| `plugin:applock:debug` | bool | `false` | Enable verbose render/hook logging in `hyprland.log` |

## Custom Prompt Protocol

`plugin:applock:prompt_binary` can point to any executable or script. The plugin invokes it with:

```text
<prompt_binary> --socket <unix_socket_path> --title <appID> [--output <monitorName>] [--x <cx> --y <cy>]
```

Your helper connects to `<unix_socket_path>` (`AF_UNIX`, `SOCK_STREAM`) and speaks a line-based protocol:

- `UNLOCK <password>\n` → returns `OK\n` (unlocks window; exit `0`) or `ERR <message>\n` (show error and allow retry).
- `CANCEL\n` → returns `OK\n` (leaves window locked; exit `0`).

## Uninstallation

Unload the plugin first so all locked windows are revealed (lock state lives in memory only).

### Manual install

```bash
hyprctl plugin unload "$HOME/.local/lib/hypr-appguard/hypr-appguard.so"
rm -f "$HOME/.local/bin/applock-setpass" "$HOME/.local/bin/applock-prompt"
rm -rf "$HOME/.local/lib/hypr-appguard"
rm -f "$HOME/.config/hypr/applock.conf"   # optional: deletes saved password hash
```

Remove the plugin load line, `hl.plugin.applock.*` keybinds, and any `plugin.applock` config block from `~/.config/hypr/hyprland.lua`, then reload with `hyprctl reload`.

### `hyprpm` install

```bash
hyprpm disable hypr-appguard
hyprpm remove hypr-appguard
hyprpm reload
rm -f "$HOME/.local/bin/applock-setpass" "$HOME/.local/bin/applock-prompt"
rm -f "$HOME/.config/hypr/applock.conf"   # optional: deletes saved password hash
```

### Emergency Unlock

If you forget your password or get locked out of a window, unload the plugin from a terminal or TTY running as your user:

```bash
hyprctl plugin unload "$HOME/.local/lib/hypr-appguard/hypr-appguard.so"
```

## Security Limitations

- **Not encryption**: `hypr-appguard` prevents Hyprland from compositing locked windows and delivering Wayland input to them. Application memory, swap, and files on disk remain unencrypted.
- **Apps keep running**: Locked applications continue executing in the background (audio, notifications, network requests).
- **Same-user IPC bypass**: Any process running as your user (or with access to Hyprland's IPC socket, TTY, or SSH) can unload the plugin.
- **Not a session locker**: Use a dedicated Wayland session locker such as `hyprlock` when stepping away from your machine.
