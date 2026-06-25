# button-wheel

`button-wheel` is a small Wayland/Sway radial launcher for phones and other button-limited devices. It was built for a Nexus 5 running postmarketOS where the hardware volume keys are easier to use than precise touch targets.

The default controls are:

- Volume Up: open the radial menu, then cycle through items.
- Volume Down: confirm the selected item.
- Power: wake the display if it is in display-sleep mode, otherwise close the focused Sway window.

The menu is data-driven from `~/.config/button-wheel/menu.conf`, so categories, commands, labels, and future hooks can be changed without editing C.

## Features

- Native Wayland/Cairo transparent radial overlay.
- Hardware key daemon using Linux input events.
- Nested menu config with `menu`, `back`, `exec`, `keep`, `cancel`, and `disabled` actions.
- Touch-friendly fuzzel helper for launcher selection.
- Rotation-aware launcher scrolling: portrait uses the touch Y axis, landscape uses X.
- Optional phone-specific display-sleep helpers.

## Dependencies

Build dependencies:

- `gcc` or `clang`
- `make`
- `pkg-config`
- `wayland-dev`
- `wayland-protocols`
- `wayland-scanner`
- `cairo-dev`
- Linux input headers

Runtime dependencies:

- Sway or a compatible wlroots compositor
- `swaymsg`
- `wtype`
- `fuzzel` for the launcher helper
- a Nerd Font if your menu labels use icons

On postmarketOS/Alpine the build packages are usually close to:

```sh
sudo apk add build-base pkgconf wayland-dev wayland-protocols cairo-dev
```

## Build

```sh
make
make install
```

If the Makefile cannot find `xdg-shell.xml`, pass it explicitly:

```sh
make XDG_SHELL_XML=/usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
```

## Menu Config

Each non-comment line is:

```text
parent_menu|label|type|value
```

Action types:

- `menu`: enter the submenu named by `value`.
- `back`: return to the menu named by `value`.
- `exec`: close the radial and run `value` through `sh -lc`.
- `keep`: run `value` and keep the radial open on the same item.
- `cancel`: close the radial.
- `disabled`: show an item without making it actionable.

Example:

```text
root|Apps|menu|apps
root|Keyboard|exec|/home/user/.local/bin/toggle-osk toggle
root|Cancel|cancel|
apps|Terminal|exec|foot
apps|Back|back|root
```

The included `examples/menu.conf` is the phone menu used for the Nexus setup. It includes app categories, window actions, screen orientation, volume controls, and power actions.

## Launcher Helper

`extras/open-launcher.sh` starts fuzzel with mouse input disabled and runs `launcher-touch-select` beside it. The helper reads touch input directly and emits `Up`, `Down`, and `Return` through `wtype`.

When Sway reports output transform `90` or `270`, the helper switches from Y-axis movement to X-axis movement. This matters on phones because a landscape display can make a vertical finger drag appear frozen if the raw touchscreen axis is still interpreted as portrait.

## Sway Integration

Start the daemon from your Sway config or session startup script:

```sh
exec_always --no-startup-id button-wheel
```

Install the menu config:

```sh
mkdir -p ~/.config/button-wheel
cp examples/menu.conf ~/.config/button-wheel/menu.conf
```

The daemon writes transient state to `/tmp/button-wheel-state` and the overlay PID to `/tmp/button-wheel-overlay.pid`.

## Phone Extras

The `extras/phone-display-sleep.sh`, `extras/phone-display-wake.sh`, and `extras/phone-power-mode.c` files are specific to the Nexus/postmarketOS experiment. They implement a display-off pseudo-sleep mode and optional cgroup CPU throttling. Treat them as examples, not portable defaults.

## Notes

This is intentionally small and hard-nosed. It is not a complete gesture framework; it is a button-first radial control surface with a config file and enough structure to add gyro/touch actions later without rewriting the whole daemon.
