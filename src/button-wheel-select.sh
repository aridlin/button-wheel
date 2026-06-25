#!/bin/sh
config="${BUTTON_WHEEL_CONFIG:-$HOME/.config/button-wheel/menu.conf}"
state="${BUTTON_WHEEL_STATE:-/tmp/button-wheel-state}"
pidfile=/tmp/button-wheel-overlay.pid

export XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/$(id -u)}"
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
	WAYLAND_DISPLAY="$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -type s -name 'wayland-*' 2>/dev/null | sort | tail -1)"
	WAYLAND_DISPLAY="${WAYLAND_DISPLAY##*/}"
	export WAYLAND_DISPLAY
fi
if [ -z "${SWAYSOCK:-}" ]; then
	SWAYSOCK="$(find "$XDG_RUNTIME_DIR" -maxdepth 1 -type s -name 'sway-ipc.*.sock' 2>/dev/null | sort | tail -1)"
	export SWAYSOCK
fi

read -r open selected menu < "$state" 2>/dev/null || {
	open=1
	selected=0
	menu=root
}
index="${1:-$selected}"
if [ "$index" = cancel ] || [ "$index" -lt 0 ] 2>/dev/null; then
	printf '0 0 root\n' > "$state"
	[ -s "$pidfile" ] && kill "$(cat "$pidfile")" 2>/dev/null || true
	exit 0
fi

line="$(awk -F'|' -v menu="$menu" -v want="$index" '
	$0 !~ /^#/ && $1 == menu {
		if (seen == want) {
			print
			exit
		}
		seen++
	}
' "$config")"
[ -n "$line" ] || {
	printf '0 0 root\n' > "$state"
	[ -s "$pidfile" ] && kill "$(cat "$pidfile")" 2>/dev/null || true
	exit 0
}

old_ifs="$IFS"
IFS='|'
set -- $line
IFS="$old_ifs"
label="$2"
type="$3"
value="$4"

signal_overlay() {
	if [ -s "$pidfile" ] && kill -0 "$(cat "$pidfile")" 2>/dev/null; then
		kill -USR1 "$(cat "$pidfile")" 2>/dev/null || true
	fi
}

case "$type" in
	menu)
		printf '1 0 %s\n' "$value" > "$state"
		signal_overlay
		;;
	back)
		printf '1 0 %s\n' "${value:-root}" > "$state"
		signal_overlay
		;;
	cancel)
		printf '0 0 root\n' > "$state"
		[ -s "$pidfile" ] && kill "$(cat "$pidfile")" 2>/dev/null || true
		;;
	exec)
		printf '0 0 root\n' > "$state"
		[ -s "$pidfile" ] && kill "$(cat "$pidfile")" 2>/dev/null || true
		setsid sh -lc "$value" >/tmp/button-wheel-action.log 2>&1 &
		;;
	disabled)
		printf '1 %s %s\n' "$index" "$menu" > "$state"
		signal_overlay
		;;
	*)
		printf '1 %s %s\n' "$index" "$menu" > "$state"
		signal_overlay
		;;
esac
