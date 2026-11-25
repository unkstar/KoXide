#!/bin/bash
set -u
LOG=/var/log/koxide/xvfb.log
mkdir -p /var/log/koxide
echo "[$(date "+%F %T")] start Xvfb :99" >> "$LOG"
/usr/bin/Xvfb :99 -screen 0 2048x1536x24 -nolisten tcp -noreset >> "$LOG" 2>&1
rc=$?
echo "[$(date "+%F %T")] Xvfb exited rc=$rc" >> "$LOG"
exit "$rc"
