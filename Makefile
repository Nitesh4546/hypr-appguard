CXX ?= g++
CC  ?= gcc
PKG_CONFIG ?= pkg-config
WAYLAND_SCANNER ?= wayland-scanner

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin

PLUGIN_TARGET := hypr-appguard.so
SETPASS_TARGET := applock-setpass
PROMPT_TARGET := applock-prompt

HYPRLAND_CFLAGS := $(shell $(PKG_CONFIG) --cflags hyprland)
SODIUM_CFLAGS   := $(shell $(PKG_CONFIG) --cflags libsodium)
SODIUM_LIBS     := $(shell $(PKG_CONFIG) --libs libsodium)
PANGOCAIRO_CFLAGS := $(shell $(PKG_CONFIG) --cflags pangocairo librsvg-2.0 gdk-pixbuf-2.0)
PANGOCAIRO_LIBS   := $(shell $(PKG_CONFIG) --libs pangocairo librsvg-2.0 gdk-pixbuf-2.0)
WAYLAND_CFLAGS  := $(shell $(PKG_CONFIG) --cflags wayland-client xkbcommon pangocairo)
WAYLAND_LIBS    := $(shell $(PKG_CONFIG) --libs wayland-client xkbcommon pangocairo)

CXXFLAGS_COMMON := -std=c++23 -O2 -Wall -Wextra -Wno-unused-parameter -Iinclude
PLUGIN_CXXFLAGS := $(CXXFLAGS_COMMON) -shared -fPIC $(HYPRLAND_CFLAGS) $(SODIUM_CFLAGS) $(PANGOCAIRO_CFLAGS)
PLUGIN_LDFLAGS  := -shared $(SODIUM_LIBS) $(PANGOCAIRO_LIBS)

PROTO_DIR := protocols
BUILD_DIR := build

XDG_SHELL_XML := /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
LAYER_SHELL_XML := $(PROTO_DIR)/wlr-layer-shell-unstable-v1.xml

PLUGIN_SRCS := src/main.cpp src/LockManager.cpp src/Auth.cpp src/SocketServer.cpp src/RenderOverlay.cpp src/IconResolver.cpp
PLUGIN_OBJS := $(patsubst src/%.cpp,$(BUILD_DIR)/plugin/%.o,$(PLUGIN_SRCS))

.PHONY: all plugin helpers clean install

all: plugin helpers

plugin: $(PLUGIN_TARGET)

helpers: $(SETPASS_TARGET) $(PROMPT_TARGET)

$(BUILD_DIR)/plugin/%.o: src/%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(PLUGIN_CXXFLAGS) -c $< -o $@

$(PLUGIN_TARGET): $(PLUGIN_OBJS)
	$(CXX) $(PLUGIN_OBJS) $(PLUGIN_LDFLAGS) -o $@

$(SETPASS_TARGET): helper/setpass.cpp src/Auth.cpp
	@mkdir -p $(BUILD_DIR)
	$(CXX) $(CXXFLAGS_COMMON) $(SODIUM_CFLAGS) $^ $(SODIUM_LIBS) -o $@

$(BUILD_DIR)/proto/xdg-shell-client-protocol.h: $(XDG_SHELL_XML)
	@mkdir -p $(dir $@)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD_DIR)/proto/xdg-shell-protocol.c: $(XDG_SHELL_XML)
	@mkdir -p $(dir $@)
	$(WAYLAND_SCANNER) private-code $< $@

$(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-client-protocol.h: $(LAYER_SHELL_XML)
	@mkdir -p $(dir $@)
	$(WAYLAND_SCANNER) client-header $< $@

$(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-protocol.c: $(LAYER_SHELL_XML)
	@mkdir -p $(dir $@)
	$(WAYLAND_SCANNER) private-code $< $@

$(PROMPT_TARGET): helper/prompt.cpp $(BUILD_DIR)/proto/xdg-shell-protocol.c $(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-protocol.c \
                  $(BUILD_DIR)/proto/xdg-shell-client-protocol.h $(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-client-protocol.h
	@mkdir -p $(BUILD_DIR)/proto
	$(CC) -O2 -fPIC -I$(BUILD_DIR)/proto -c $(BUILD_DIR)/proto/xdg-shell-protocol.c -o $(BUILD_DIR)/proto/xdg-shell-protocol.o
	$(CC) -O2 -fPIC -I$(BUILD_DIR)/proto -c $(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-protocol.c -o $(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-protocol.o
	$(CXX) $(CXXFLAGS_COMMON) -I$(BUILD_DIR)/proto $(WAYLAND_CFLAGS) helper/prompt.cpp \
		$(BUILD_DIR)/proto/xdg-shell-protocol.o $(BUILD_DIR)/proto/wlr-layer-shell-unstable-v1-protocol.o \
		$(WAYLAND_LIBS) -o $@

install: helpers
	install -Dm755 $(SETPASS_TARGET) $(DESTDIR)$(BINDIR)/$(SETPASS_TARGET)
	install -Dm755 $(PROMPT_TARGET) $(DESTDIR)$(BINDIR)/$(PROMPT_TARGET)

clean:
	rm -rf $(BUILD_DIR) $(PLUGIN_TARGET) $(SETPASS_TARGET) $(PROMPT_TARGET)
