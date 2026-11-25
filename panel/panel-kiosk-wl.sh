#!/bin/bash
# WL 后端：sway headless（GPU 合成）+ Chromium(Wayland) + wl-present（lease 零拷贝上屏）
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

pkill -9 -f wl-present 2>/dev/null || true
pkill -9 -f chromium 2>/dev/null || true
pkill -9 -f sway 2>/dev/null || true
sleep 1
rm -rf /tmp/xdg; mkdir -p /tmp/xdg; chmod 700 /tmp/xdg
# 让 libinput 看到宿主 udev 数据库（容器 /run 是 tmpfs，用软链接绕过）
if [ -d /host-udev/data ]; then rm -rf /run/udev; ln -s /host-udev /run/udev; fi

setsid sway > /var/log/sway.log 2>&1 &
for i in $(seq 1 40); do
    [ -S /tmp/xdg/wayland-1 ] && break
    sleep 0.5
done
[ -S /tmp/xdg/wayland-1 ] || { echo "sway failed" >&2; tail -3 /var/log/sway.log >&2; exit 1; }

SWAYSOCK=$(ls /tmp/xdg/sway-ipc.*.sock 2>/dev/null | head -1)
export SWAYSOCK
swaymsg output HEADLESS-1 mode "${W}x${H}" >/dev/null 2>&1 || true

# 触摸注入：virtual pointer，不需要 libinput/session
setsid /usr/local/bin/wl-inject > /var/log/wl-inject.log 2>&1 &
sleep 1
setsid chromium --ozone-platform=wayland --enable-features=UseOzonePlatform --kiosk --no-sandbox \
  --disable-dev-shm-usage --disable-gpu --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  "$URL" > /var/log/chromium.log 2>&1 &
sleep 6
echo "backend=WL starting presenter"
/usr/local/bin/wl-present --seconds 86400 --fps 60 --log-level 2 > /var/log/panel-present.log 2>&1
echo "presenter exited rc=$?" >&2
pkill -9 -f chromium 2>/dev/null || true
pkill -9 -f sway 2>/dev/null || true
exit 1
