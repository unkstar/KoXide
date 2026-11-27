#!/bin/bash
# kiosk-x.sh — 在 X 显示上跑 Chromium kiosk（自动读 /etc/koxide/display.conf 的 URL 与副屏分辨率）
set -u
[ -r /usr/local/lib/koxide-common.sh ] && . /usr/local/lib/koxide-common.sh && koxide_load_display_env
DISP=${1:-:99}
URL=${2:-${PANEL_URL:-http://127.0.0.1:8899/}}
W=${PANEL_W:-2048}
H=${PANEL_H:-1536}
LOG=/var/log/koxide/kiosk-x.log
mkdir -p /var/log/koxide
export DISPLAY=$DISP
echo "[$(date "+%F %T")] start chromium on $DISP (${W}x${H}) url=$URL" >> "$LOG"
setsid /usr/bin/chromium --kiosk --no-sandbox --remote-debugging-port=9222 --no-zygote --disable-dev-shm-usage --disable-gpu \
  --user-data-dir=/tmp/chromium-kiosk-x --window-size="${W},${H}" --window-position=0,0 \
  --no-first-run --disable-infobars "$URL" >> "$LOG" 2>&1 &
pid=$!
wait $pid
rc=$?
echo "[$(date "+%F %T")] chromium exited rc=$rc" >> "$LOG"
exit "$rc"
