CC ?= cc
PKG_CONFIG ?= pkg-config
PREFIX ?= $(HOME)/.local
BINDIR ?= $(PREFIX)/bin
CONFIG_DIR ?= $(HOME)/.config/button-wheel
BUILD_DIR ?= build

XDG_SHELL_XML ?= $(firstword \
	$(wildcard /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml) \
	$(wildcard /usr/share/qt6/wayland/protocols/xdg-shell/xdg-shell.xml) \
	$(wildcard /usr/share/qt5/wayland/protocols/xdg-shell/xdg-shell.xml))

CFLAGS ?= -O2 -Wall -Wextra
WAYLAND_CFLAGS := $(shell $(PKG_CONFIG) --cflags wayland-client cairo)
WAYLAND_LIBS := $(shell $(PKG_CONFIG) --libs wayland-client cairo)

.PHONY: all install clean check-protocol

all: $(BUILD_DIR)/button-wheel $(BUILD_DIR)/button-wheel-overlay $(BUILD_DIR)/launcher-touch-select

check-protocol:
	@test -n "$(XDG_SHELL_XML)" || { echo "xdg-shell.xml not found; install wayland-protocols or pass XDG_SHELL_XML=/path/to/xdg-shell.xml"; exit 1; }

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/xdg-shell-client-protocol.h: | $(BUILD_DIR) check-protocol
	wayland-scanner client-header "$(XDG_SHELL_XML)" "$@"

$(BUILD_DIR)/xdg-shell-protocol.c: | $(BUILD_DIR) check-protocol
	wayland-scanner private-code "$(XDG_SHELL_XML)" "$@"

$(BUILD_DIR)/button-wheel: src/button-wheel.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o "$@" "$<"

$(BUILD_DIR)/button-wheel-overlay: src/button-wheel-overlay.c $(BUILD_DIR)/xdg-shell-protocol.c $(BUILD_DIR)/xdg-shell-client-protocol.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -I$(BUILD_DIR) $(WAYLAND_CFLAGS) -o "$@" src/button-wheel-overlay.c $(BUILD_DIR)/xdg-shell-protocol.c $(WAYLAND_LIBS) -lm

$(BUILD_DIR)/launcher-touch-select: src/launcher-touch-select.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -o "$@" "$<"

install: all
	install -d "$(BINDIR)" "$(CONFIG_DIR)"
	install -m 0755 "$(BUILD_DIR)/button-wheel" "$(BINDIR)/button-wheel"
	install -m 0755 "$(BUILD_DIR)/button-wheel-overlay" "$(BINDIR)/button-wheel-overlay"
	install -m 0755 "$(BUILD_DIR)/launcher-touch-select" "$(BINDIR)/launcher-touch-select"
	install -m 0755 src/button-wheel-select.sh "$(BINDIR)/button-wheel-select"
	@test -f "$(CONFIG_DIR)/menu.conf" || install -m 0644 examples/menu.conf "$(CONFIG_DIR)/menu.conf"

clean:
	rm -rf "$(BUILD_DIR)"
