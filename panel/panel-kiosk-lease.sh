#!/bin/bash
# panel-kiosk v2 —— Xorg 直接跑在 Kodi 的 DRM lease 上（无 Xvfb、无 FIFO、无 panel-grab）
set -u
export DISPLAY=:99
export TZ=Asia/Shanghai
W=2048; H=1536; SCALE=2
DW=$((W / SCALE)); DH=$((H / SCALE))
URL=$(printenv PANEL_URL 2>/dev/null || true)
if [ -z "$URL" ]; then URL="http://127.0.0.1/panel/index.html"; fi
PROFILE=/root/.chromium-kiosk

pkill -f chromium 2>/dev/null || true
pkill -f xorg-lease-launch 2>/dev/null || true
pkill -f "Xorg :99" 2>/dev/null || true
pkill -f "Xvfb :99" 2>/dev/null || true
pkill -f panel-grab 2>/dev/null || true
sleep 1
rm -f /tmp/.X99-lock /tmp/.X11-unix/X99 2>/dev/null || true

setsid /usr/local/bin/xorg-lease-launch :99 > /var/log/xorg-lease.log 2>&1 &
for i in $(seq 1 60); do
    if xdpyinfo -display :99 >/dev/null 2>&1; then break; fi
    sleep 0.5
done
if ! xdpyinfo -display :99 >/dev/null 2>&1; then
    echo "Xorg on lease failed to start" >&2
    tail -5 /var/log/Xorg.99.log 2>/dev/null >&2
    exit 1
fi

DISPLAY=:99 xset s off 2>/dev/null || true
DISPLAY=:99 xset s noblank 2>/dev/null || true
DISPLAY=:99 xset -dpms 2>/dev/null || true
DISPLAY=:99 xset dpms 0 0 0 2>/dev/null || true

setsid chromium --kiosk --no-sandbox --disable-dev-shm-usage --disable-gpu --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --window-position=0,0 \
  --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  --autoplay-policy=no-user-gesture-required \
  "$URL" > /var/log/chromium.log 2>&1 &
sleep 8
echo "kiosk(lease) started: $URL"
