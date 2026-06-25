#!/bin/sh
set -eu

prefix="${PREFIX:-$HOME/.local}"
config_dir="${BUTTON_WHEEL_CONFIG_DIR:-$HOME/.config/button-wheel}"

make PREFIX="$prefix" CONFIG_DIR="$config_dir" install

printf 'Installed button-wheel to %s/bin\n' "$prefix"
printf 'Menu config: %s/menu.conf\n' "$config_dir"
