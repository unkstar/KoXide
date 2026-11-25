#!/bin/bash
# panel-present: lease + scanout only; restarts do not touch sway/chromium
set -u
export XDG_RUNTIME_DIR=/tmp/xdg
export WAYLAND_DISPLAY=wayland-1
CONF=/etc/koxide/panel.conf
FPS=60
if [ -r "$CONF" ]; then
    v=$(sed -n "s/^[[:space:]]*capture_fps[[:space:]]*=[[:space:]]*//p" "$CONF" | head -1 | tr -dc "0-9")
    [ -n "$v" ] && FPS=$v
fi
for i in $(seq 1 60); do [ -S /tmp/xdg/wayland-1 ] && break; sleep 0.5; done
[ -S /tmp/xdg/wayland-1 ] || { echo "no wayland socket" >&2; exit 1; }
exec /usr/local/bin/wl-present --seconds 86400 --fps "$FPS" --log-level 2 --name wayland