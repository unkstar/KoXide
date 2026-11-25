#!/bin/bash
# 切到 X 后端时：停掉 wayland 的触摸注入器，改用 XTest 注入器接管 9500
pkill -9 -f wl-inject 2>/dev/null || true
pkill -9 -f kx-xinject 2>/dev/null || true
sleep 0.5
exec /opt/lab/shim/kx-xinject :99 9500 >> /var/log/kx-xinject.log 2>&1
