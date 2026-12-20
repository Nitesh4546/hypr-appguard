cmake_minimum_required(VERSION 3.20)
project(hypr-appguard LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(PkgConfig REQUIRED)
pkg_check_modules(HYPRLAND REQUIRED hyprland)
pkg_check_modules(SODIUM REQUIRED libsodium)
pkg_check_modules(PANGOCAIRO REQUIRED pangocairo librsvg-2.0 gdk-pixbuf-2.0)
pkg_check_modules(WAYLAND_CLIENT REQUIRED wayland-client)
pkg_check_modules(XKBCOMMON REQUIRED xkbcommon)

find_program(WAYLAND_SCANNER wayland-scanner REQUIRED)

# Plugin shared library
add_library(hypr-appguard SHARED
    src/main.cpp
    src/LockManager.cpp
    src/Auth.cpp
    src/SocketServer.cpp
    src/RenderOverlay.cpp
    src/IconResolver.cpp
)
set_target_properties(hypr-appguard PROPERTIES PREFIX "")
target_include_directories(hypr-appguard PRIVATE
    include
    ${HYPRLAND_INCLUDE_DIRS}
    ${SODIUM_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
)
target_compile_options(hypr-appguard PRIVATE
    -Wall -Wextra -Wno-unused-parameter
    ${HYPRLAND_CFLAGS_OTHER}
)
target_link_libraries(hypr-appguard PRIVATE
    ${SODIUM_LIBRARIES}
    ${PANGOCAIRO_LIBRARIES}
)

# CLI password setter
add_executable(applock-setpass
    helper/setpass.cpp
    src/Auth.cpp
)
target_include_directories(applock-setpass PRIVATE include ${SODIUM_INCLUDE_DIRS})
target_link_libraries(applock-setpass PRIVATE ${SODIUM_LIBRARIES})

# Wayland layer-shell prompt helper
set(PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/proto")
file(MAKE_DIRECTORY "${PROTO_GEN_DIR}")

set(XDG_SHELL_XML "/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml")
set(LAYER_SHELL_XML "${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml")

add_custom_command(
    OUTPUT "${PROTO_GEN_DIR}/xdg-shell-client-protocol.h" "${PROTO_GEN_DIR}/xdg-shell-protocol.c"
    COMMAND ${WAYLAND_SCANNER} client-header "${XDG_SHELL_XML}" "${PROTO_GEN_DIR}/xdg-shell-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} private-code "${XDG_SHELL_XML}" "${PROTO_GEN_DIR}/xdg-shell-protocol.c"
    DEPENDS "${XDG_SHELL_XML}"
)

add_custom_command(
    OUTPUT "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h" "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    COMMAND ${WAYLAND_SCANNER} client-header "${LAYER_SHELL_XML}" "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h"
    COMMAND ${WAYLAND_SCANNER} private-code "${LAYER_SHELL_XML}" "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    DEPENDS "${LAYER_SHELL_XML}"
)

add_executable(applock-prompt
    helper/prompt.cpp
    "${PROTO_GEN_DIR}/xdg-shell-protocol.c"
    "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-protocol.c"
    "${PROTO_GEN_DIR}/xdg-shell-client-protocol.h"
    "${PROTO_GEN_DIR}/wlr-layer-shell-unstable-v1-client-protocol.h"
)
target_include_directories(applock-prompt PRIVATE
    include
    "${PROTO_GEN_DIR}"
    ${WAYLAND_CLIENT_INCLUDE_DIRS}
    ${XKBCOMMON_INCLUDE_DIRS}
    ${PANGOCAIRO_INCLUDE_DIRS}
)
target_link_libraries(applock-prompt PRIVATE
    ${WAYLAND_CLIENT_LIBRARIES}
    ${XKBCOMMON_LIBRARIES}
    ${PANGOCAIRO_LIBRARIES}
    m
)

install(TARGETS applock-setpass applock-prompt RUNTIME DESTINATION bin)
