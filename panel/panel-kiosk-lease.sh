#!/bin/bash
# panel-kiosk v3 —— 长驻：lease Xorg + Chromium；Kodi 重启导致 lease 丢失时退出，由 systemd 拉起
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
sleep 1
rm -f /tmp/.X99-lock /tmp/.X11-unix/X99 2>/dev/null || true

/usr/local/bin/xorg-lease-launch :99 > /var/log/xorg-lease.log 2>&1 &
LAUNCHER=$!
for i in $(seq 1 120); do
    if xdpyinfo -display :99 >/dev/null 2>&1; then break; fi
    kill -0 "$LAUNCHER" 2>/dev/null || { echo "launcher exited early" >&2; tail -3 /var/log/xorg-lease.log >&2; exit 1; }
    sleep 0.5
done
if ! xdpyinfo -display :99 >/dev/null 2>&1; then
    echo "Xorg on lease failed to start" >&2
    tail -5 /var/log/Xorg.99.log 2>/dev/null >&2
    kill "$LAUNCHER" 2>/dev/null || true
    exit 1
fi

xset s off 2>/dev/null || true
xset s noblank 2>/dev/null || true
xset -dpms 2>/dev/null || true
xset dpms 0 0 0 2>/dev/null || true

setsid chromium --kiosk --no-sandbox --disable-dev-shm-usage --disable-gpu --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --window-position=0,0 \
  --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  --autoplay-policy=no-user-gesture-required \
  "$URL" > /var/log/chromium.log 2>&1 &
echo "kiosk(lease) started: $URL"

wait "$LAUNCHER"
echo "lease lost (kodi restarted?), stopping chromium" >&2
pkill -f chromium 2>/dev/null || true
exit 1
