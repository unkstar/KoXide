#!/bin/bash
# kiosk-x.sh — 在 X 显示上跑 Chromium kiosk（setsid 启动，兼容容器/systemd 环境）
set -u
DISP=${1:-:99}
URL=${2:-http://127.0.0.1/panel/index.html}
LOG=/var/log/koxide/kiosk-x.log
mkdir -p /var/log/koxide
export DISPLAY=$DISP
echo "[$(date "+%F %T")] start chromium on $DISP" >> "$LOG"
setsid /usr/bin/chromium --kiosk --no-sandbox --no-zygote --disable-dev-shm-usage --disable-gpu \
  --user-data-dir=/tmp/chromium-kiosk-x --window-size=2048,1536 --window-position=0,0 \
  --no-first-run --disable-infobars "$URL" >> "$LOG" 2>&1 &
pid=$!
wait $pid
rc=$?
echo "[$(date "+%F %T")] chromium exited rc=$rc" >> "$LOG"
exit "$rc"
