#!/bin/bash
# A 后端：Xorg 直接跑在 Kodi 的 DRM lease 上
set -u
export DISPLAY=:99
export TZ=Asia/Shanghai
W=2048; H=1536; SCALE=2
DW=$((W / SCALE)); DH=$((H / SCALE))
URL=$(printenv PANEL_URL 2>/dev/null || true)
[ -z "$URL" ] && URL="http://127.0.0.1/panel/index.html"
PROFILE=/root/.chromium-kiosk

pkill -f chromium 2>/dev/null || true
pkill -f xorg-lease-launch 2>/dev/null || true
pkill -f "Xorg :99" 2>/dev/null || true
pkill -f panel-present 2>/dev/null || true
sleep 1
rm -f /tmp/.X99-lock /tmp/.X11-unix/X99 2>/dev/null || true

/usr/local/bin/xorg-lease-launch :99 > /var/log/xorg-lease.log 2>&1 &
LAUNCHER=$!
for i in $(seq 1 120); do
    xdpyinfo -display :99 >/dev/null 2>&1 && break
    kill -0 "$LAUNCHER" 2>/dev/null || { echo "launcher exited early" >&2; exit 1; }
    sleep 0.5
done
xdpyinfo -display :99 >/dev/null 2>&1 || { echo "Xorg failed" >&2; kill "$LAUNCHER" 2>/dev/null; exit 1; }

xset s off 2>/dev/null || true
xset s noblank 2>/dev/null || true
xset -dpms 2>/dev/null || true

setsid chromium --kiosk --no-sandbox --disable-dev-shm-usage --disable-gpu --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --window-position=0,0 \
  --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  --autoplay-policy=no-user-gesture-required \
  "$URL" > /var/log/chromium.log 2>&1 &
echo "backend=A started"
wait "$LAUNCHER"
echo "lease lost (kodi restart?)" >&2
pkill -f chromium 2>/dev/null || true
exit 1
