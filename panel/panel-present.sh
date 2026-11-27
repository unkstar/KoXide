#!/bin/bash
# panel-present.sh — Wayland DRM lease 呈现进程（崩溃重启不影响 sway/Chromium 会话）
set -u
[ -r /usr/local/lib/koxide-common.sh ] && . /usr/local/lib/koxide-common.sh && koxide_load_display_env
export XDG_RUNTIME_DIR=/tmp/xdg
export WAYLAND_DISPLAY=wayland-1

FPS=${CAPTURE_FPS:-60}
SRC=${SOURCE_NAME:-wayland}
for _ in $(seq 1 60); do [ -S /tmp/xdg/wayland-1 ] && break; sleep 0.5; done
[ -S /tmp/xdg/wayland-1 ] || { echo "no wayland socket" >&2; exit 1; }
exec /usr/local/bin/wl-present --fps "$FPS" --log-level 2 --name "$SRC"
