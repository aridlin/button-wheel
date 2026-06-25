#!/bin/sh
export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
	WAYLAND_DISPLAY="$(basename "$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -type s -name 'wayland-*' | sort | tail -1)")"
	export WAYLAND_DISPLAY
fi

if pgrep -x wmenu >/dev/null 2>&1; then
	pkill -x wmenu 2>/dev/null || true
fi
pkill -x wmenu-run 2>/dev/null || true

if pgrep -x fuzzel >/dev/null 2>&1; then
	pkill -x fuzzel 2>/dev/null || true
	exit 0
fi

if command -v fuzzel >/dev/null 2>&1; then
	fuzzel \
		--prompt 'VAULT> ' \
		--width 24 \
		--lines 8 \
		--font 'monospace:size=20' \
		--terminal 'foot -e' \
		--layer overlay \
		--keyboard-focus exclusive \
		--no-mouse \
		--background-color 06110ed8 \
		--selection-color 4fae78dd \
		--selection-text-color 00130bff \
		--border-color 4fae78cc &
	fuzzel_pid=$!
	sleep 0.25
	if command -v launcher-touch-select >/dev/null 2>&1; then
		setsid launcher-touch-select "$fuzzel_pid" external-lifecycle >/tmp/launcher-touch-select.log 2>&1 &
		helper_pid=$!
	fi
	wait "$fuzzel_pid"
	status=$?
	if [ -n "${helper_pid:-}" ]; then
		kill "$helper_pid" 2>/dev/null || true
	fi
	exit "$status"
fi

if command -v wmenu-run >/dev/null 2>&1; then
	exec wmenu-run -i -p 'VAULT> ' -l 8 -f 'monospace 14'
fi

if pgrep -f 'wofi .*--prompt VAULT' >/dev/null 2>&1; then
	pkill -f 'wofi .*--prompt VAULT' 2>/dev/null || true
	exit 0
fi

exec wofi --show drun --conf "$HOME/.config/wofi/marathon.conf" --style "$HOME/.config/wofi/marathon.css" --prompt VAULT
