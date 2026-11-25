#!/bin/bash
pkill -9 -f kx-xvfb 2>/dev/null || true
sleep 0.5
exec /opt/lab/shim/kx-xvfb --display :99 --fps 15 --log-level 2 >> /var/log/kx-xvfb.log 2>&1
