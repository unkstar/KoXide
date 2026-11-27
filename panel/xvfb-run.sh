#!/bin/bash
# xvfb-run.sh — 按副屏分辨率动态启动 Xvfb :99（带 -fbdir 供 kx-xvfb 直读）
set -u
[ -r /usr/local/lib/koxide-common.sh ] && . /usr/local/lib/koxide-common.sh && koxide_load_display_env
W=${PANEL_W:-2048}
H=${PANEL_H:-1536}
LOG=/var/log/koxide/xvfb.log
mkdir -p /var/log/koxide /tmp/xvfbdir
echo "[$(date "+%F %T")] start Xvfb :99 (${W}x${H}x24, -fbdir)" >> "$LOG"
rm -f /tmp/.X99-lock
setsid /usr/bin/Xvfb :99 -screen 0 "${W}x${H}x24" -fbdir /tmp/xvfbdir -nolisten tcp -noreset >> "$LOG" 2>&1 &
pid=$!
wait $pid
rc=$?
echo "[$(date "+%F %T")] Xvfb exited rc=$rc" >> "$LOG"
exit "$rc"
