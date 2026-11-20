#!/bin/bash
# 后端分发：/etc/panel-backend 内容 A | B-full | B-damage | WL
set -u
BACKEND=$(head -1 /etc/panel-backend 2>/dev/null | tr -d ' \r\n' || true)
[ -z "$BACKEND" ] && BACKEND="A"
echo "panel backend: $BACKEND"
pkill -f chromium 2>/dev/null || true
pkill -f xorg-lease-launch 2>/dev/null || true
pkill -f "Xorg :99" 2>/dev/null || true
pkill -f "Xvfb :99" 2>/dev/null || true
pkill -f panel-present 2>/dev/null || true
pkill -f wl-present 2>/dev/null || true
pkill -f sway 2>/dev/null || true
sleep 1
case "$BACKEND" in
  A) exec /usr/local/bin/panel-kiosk-a.sh ;;
  B-full|B-damage) exec /usr/local/bin/panel-kiosk-b.sh "$BACKEND" ;;
  WL) exec /usr/local/bin/panel-kiosk-wl.sh ;;
  *) echo "unknown backend $BACKEND, falling back to A" >&2; exec /usr/local/bin/panel-kiosk-a.sh ;;
esac
