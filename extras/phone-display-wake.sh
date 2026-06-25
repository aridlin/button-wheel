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

/usr/local/bin/phone-power-mode wake >/tmp/phone-power-mode-wake.log 2>&1 || true

for _ in 1 2 3 4 5; do
	swaymsg output DSI-1 power on >/tmp/phone-display-wake.log 2>&1 || true
	swaymsg output DSI-1 dpms on >>/tmp/phone-display-wake.log 2>&1 || true
	swaymsg output DSI-1 enable >>/tmp/phone-display-wake.log 2>&1 || true
	if swaymsg -t get_outputs 2>/dev/null | grep -A35 '"name": "DSI-1"' | grep -q '"power": true'; then
		rm -f /tmp/phone-display-sleeping
		exit 0
	fi
	sleep 0.2
done

exit 1
