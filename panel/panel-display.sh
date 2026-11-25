#!/bin/bash
# panel-display: sway headless + Chromium (session host, survives presenter restarts)
set -u
export XDG_RUNTIME_DIR=/tmp/xdg
export WLR_BACKENDS=headless
export WLR_RENDERER=gles2
export WLR_EGL_NO_MODIFIERS=1
export WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128
export WAYLAND_DISPLAY=wayland-1
export TZ=Asia/Shanghai
W=2048; H=1536; SCALE=2
DW=$((W / SCALE)); DH=$((H / SCALE))
URL=$(printenv PANEL_URL 2>/dev/null || true)
[ -z "$URL" ] && URL="http://127.0.0.1/panel/index.html"
PROFILE=/root/.chromium-wl

pkill -9 -f chromium 2>/dev/null || true
pkill -9 -f sway 2>/dev/null || true
sleep 1
rm -rf /tmp/xdg; mkdir -p /tmp/xdg; chmod 700 /tmp/xdg
if [ -d /host-udev/data ]; then rm -rf /run/udev; ln -s /host-udev /run/udev; fi

sway > /var/log/sway.log 2>&1 &
SWAY_PID=$!
for i in $(seq 1 40); do [ -S /tmp/xdg/wayland-1 ] && break; sleep 0.5; done
[ -S /tmp/xdg/wayland-1 ] || { echo "sway failed" >&2; tail -3 /var/log/sway.log >&2; exit 1; }

SWAYSOCK=$(ls /tmp/xdg/sway-ipc.*.sock 2>/dev/null | head -1)
export SWAYSOCK
swaymsg output HEADLESS-1 mode "$W"x"$H" >/dev/null 2>&1 || true

setsid /usr/local/bin/wl-inject > /var/log/wl-inject.log 2>&1 &
sleep 1
setsid chromium --ozone-platform=wayland --enable-features=UseOzonePlatform --kiosk --no-sandbox \
  --disable-dev-shm-usage --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  "$URL" > /var/log/chromium.log 2>&1 &

echo "display up: $W x $H, chromium launched"
wait "$SWAY_PID"
echo "sway exited rc=$?" >&2
exit 1
