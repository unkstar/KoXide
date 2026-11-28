#!/bin/bash
# panel-display.sh — sway headless + wl-inject(Unix socket) + Chromium（按 display.conf 与副屏分辨率动态启动）
set -u
[ -r /usr/local/lib/koxide-common.sh ] && . /usr/local/lib/koxide-common.sh && koxide_load_display_env

export XDG_RUNTIME_DIR=/tmp/xdg
export WLR_BACKENDS=headless
export WLR_RENDERER=gles2
export WLR_EGL_NO_MODIFIERS=1
export WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128
export WAYLAND_DISPLAY=wayland-1
export TZ=${TZ:-Asia/Shanghai}

W=${PANEL_W:-2048}
H=${PANEL_H:-1536}
SCALE=${UI_SCALE:-2}
case "$SCALE" in ""|*[!0-9.]*) SCALE=2 ;; esac
DW=$(awk -v w="$W" -v s="$SCALE" 'BEGIN{if(s<=0)s=1; printf "%d", w/s}')
DH=$(awk -v h="$H" -v s="$SCALE" 'BEGIN{if(s<=0)s=1; printf "%d", h/s}')
URL=${PANEL_URL:-http://127.0.0.1/panel/index.html}
SRC=${SOURCE_NAME:-wayland}
TOUCH_SOCK="/opt/panel/touch-${SRC}.sock"
PROFILE=${CHROME_PROFILE:-/root/.chromium-wl}
LOGDIR=/var/log/koxide
mkdir -p "$LOGDIR" "$PROFILE"
rm -f "$PROFILE/SingletonLock" "$PROFILE/SingletonSocket" "$PROFILE/SingletonCookie" 2>/dev/null || true

pkill -TERM -f chromium 2>/dev/null || true
pkill -TERM -f wl-inject 2>/dev/null || true
pkill -TERM -f sway 2>/dev/null || true
sleep 1
pkill -9 -f chromium 2>/dev/null || true
pkill -9 -f sway 2>/dev/null || true
rm -rf /tmp/xdg; mkdir -p /tmp/xdg; chmod 700 /tmp/xdg
if [ -d /host-udev/data ]; then rm -rf /run/udev; ln -s /host-udev /run/udev; fi

sway > "$LOGDIR/sway.log" 2>&1 &
SWAY_PID=$!
for _ in $(seq 1 40); do [ -S /tmp/xdg/wayland-1 ] && break; sleep 0.5; done
[ -S /tmp/xdg/wayland-1 ] || { echo "sway failed" >&2; tail -5 "$LOGDIR/sway.log" >&2; exit 1; }

SWAYSOCK=$(ls /tmp/xdg/sway-ipc.*.sock 2>/dev/null | head -1)
export SWAYSOCK
swaymsg output HEADLESS-1 mode "${W}x${H}" >/dev/null 2>&1 || true

setsid /usr/local/bin/wl-inject --unix "$TOUCH_SOCK" > "$LOGDIR/wl-inject.log" 2>&1 &
sleep 0.5
EXTRA_ARGS=()
if [ -n "${CHROME_EXTRA_ARGS:-}" ]; then
    # shellcheck disable=SC2206
    EXTRA_ARGS=(${CHROME_EXTRA_ARGS})
fi
setsid chromium --ozone-platform=wayland --enable-features=UseOzonePlatform --kiosk --no-sandbox \
  --disable-dev-shm-usage --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars --hide-scrollbars \
  --window-size="$DW,$DH" --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  "${EXTRA_ARGS[@]}" \
  "$URL" > "$LOGDIR/chromium.log" 2>&1 &

echo "display up: ${W}x${H} (scale=$SCALE, source=$SRC, touch=$TOUCH_SOCK), url=$URL"
wait "$SWAY_PID"
echo "sway exited rc=$?" >&2
exit 1
