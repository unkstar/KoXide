#!/bin/bash
set -u
LOG=/var/log/koxide/xvfb.log
mkdir -p /var/log/koxide /tmp/xvfbdir
echo "[$(date "+%F %T")] start Xvfb :99 with -fbdir (setsid)" >> "$LOG"
rm -f /tmp/.X99-lock
setsid /usr/bin/Xvfb :99 -screen 0 2048x1536x24 -fbdir /tmp/xvfbdir -nolisten tcp -noreset >> "$LOG" 2>&1 &
pid=$!
wait $pid
rc=$?
echo "[$(date "+%F %T")] Xvfb exited rc=$rc" >> "$LOG"
exit "$rc"
