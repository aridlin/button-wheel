#!/bin/sh
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
	WAYLAND_DISPLAY="$(basename "$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -type s -name 'wayland-*' | sort | tail -1)")"
	export WAYLAND_DISPLAY
fi
if [ -z "${SWAYSOCK:-}" ]; then
	SWAYSOCK="$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -type s -name 'sway-ipc.*.sock' 2>/dev/null | sort | tail -1)"
	export SWAYSOCK
fi

pkill -x fuzzel 2>/dev/null || true
pkill -f '[/]home/aridlin/.local/bin/launcher-touch-select' 2>/dev/null || true
pkill -x wvkbd-mobintl 2>/dev/null || true

/usr/local/bin/phone-power-mode sleep >/tmp/phone-power-mode.log 2>&1 || true
printf '1\n' >/tmp/phone-display-sleeping
swaymsg output DSI-1 power off >/tmp/phone-display-sleep.log 2>&1 ||
	swaymsg output DSI-1 dpms off >/tmp/phone-display-sleep.log 2>&1
