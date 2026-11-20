#!/bin/bash
# B 后端：Xvfb 常驻 + 呈现进程直接翻页（--full 整帧 / 默认脏区）
set -u
MODE="${1:-B-damage}"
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
pkill -f "Xvfb :99" 2>/dev/null || true
pkill -f panel-present 2>/dev/null || true
sleep 1
rm -f /tmp/.X99-lock /tmp/.X11-unix/X99 2>/dev/null || true

setsid Xvfb :99 -screen 0 "${W}x${H}x24" -nolisten tcp -ac > /var/log/xvfb.log 2>&1 &
for i in $(seq 1 60); do
    xdpyinfo -display :99 >/dev/null 2>&1 && break
    sleep 0.5
done
xdpyinfo -display :99 >/dev/null 2>&1 || { echo "Xvfb failed" >&2; exit 1; }

setsid chromium --kiosk --no-sandbox --disable-dev-shm-usage --disable-gpu --num-raster-threads=4 \
  --no-first-run --no-default-browser-check --disable-infobars \
  --window-size="$DW,$DH" --window-position=0,0 \
  --force-device-scale-factor="$SCALE" \
  --user-data-dir="$PROFILE" --ignore-certificate-errors \
  --remote-debugging-port=9222 --lang=zh-CN --disable-features=TranslateUI,Translate \
  --autoplay-policy=no-user-gesture-required \
  "$URL" > /var/log/chromium.log 2>&1 &
sleep 6

ARGS=""
[ "$MODE" = "B-full" ] && ARGS="--full"
echo "backend=$MODE starting presenter"
/usr/local/bin/panel-present $ARGS > /var/log/panel-present.log 2>&1
echo "presenter exited (lease lost?)" >&2
pkill -f chromium 2>/dev/null || true
pkill -f "Xvfb :99" 2>/dev/null || true
exit 1
