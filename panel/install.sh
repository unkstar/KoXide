#!/bin/bash
# install.sh — 容器内离线安装脚本（解包 koxide-*.tar.gz 后执行；宿主侧推荐使用 koxide deploy）
set -u
PREFIX=${PREFIX:-/usr/local}
GRACEFUL=0
RESTART=1
while [ $# -gt 0 ]; do
  case "$1" in
    --graceful) GRACEFUL=1; shift;;
    --no-restart) RESTART=0; shift;;
    --prefix) PREFIX=$2; shift 2;;
    *) echo "unknown arg: $1" >&2; exit 2;;
  esac
done
[ "$(id -u)" = "0" ] || { echo "需要 root" >&2; exit 1; }
HERE=$(cd "$(dirname "$0")" && pwd)

echo "== 确保 koxide 组"
getent group koxide >/dev/null || groupadd -g 1000 koxide 2>/dev/null || true

echo "== 停止服务"
if [ "$GRACEFUL" = "1" ] && [ -x "$PREFIX/bin/koxide-ctl" ]; then
  echo "-- 归还租约（graceful）"
  "$PREFIX/bin/koxide-ctl" revoke >/dev/null 2>&1 || true
  sleep 1
fi
systemctl stop koxide-agent panel-present panel-x-pipe panel-x-dma panel-xorg-present 2>/dev/null || true

echo "== 备份旧文件到 /var/backups/koxide"
BK=/var/backups/koxide/$(date +%Y%m%d-%H%M%S)
mkdir -p "$BK"
[ -e "$PREFIX/lib/libkoxide-panel.so" ] && cp -a "$PREFIX/lib/libkoxide-panel.so" "$BK"/ 2>/dev/null || true
for f in "$HERE"/bin/*; do [ -e "$f" ] || continue; b=$(basename "$f"); [ -e "$PREFIX/bin/$b" ] && cp -a "$PREFIX/bin/$b" "$BK"/ 2>/dev/null; done

echo "== 安装文件到 $PREFIX"
mkdir -p "$PREFIX/bin" "$PREFIX/lib" /usr/share/koxide /etc/systemd/system /etc/koxide /var/log/koxide /etc/logrotate.d
install -m 0755 "$HERE"/bin/* "$PREFIX/bin/"
for f in "$HERE"/bin/*; do b=$(basename "$f"); [ -s "$PREFIX/bin/$b" ] || { echo "错误：empty after install: $b" >&2; exit 1; }; done
install -m 0644 "$HERE"/lib/libkoxide-panel.so "$PREFIX/lib/libkoxide-panel.so"
ln -sf "$PREFIX/lib/libkoxide-panel.so" "$PREFIX/lib/libpanelhook50.so"
[ -e "$HERE/lib/koxide-common.sh" ] && install -m 0644 "$HERE/lib/koxide-common.sh" "$PREFIX/lib/koxide-common.sh"
[ -e "$HERE/etc/koxide.logrotate" ] && install -m 0644 "$HERE/etc/koxide.logrotate" /etc/logrotate.d/koxide
[ -e "$HERE/assets/pm5544_4k.rgb.gz" ] && install -m 0644 "$HERE/assets/pm5544_4k.rgb.gz" /usr/share/koxide/
[ -d "$HERE/units" ] && install -m 0644 "$HERE"/units/*.service /etc/systemd/system/

echo "== 配置"
mkdir -p /opt/panel
[ -e /opt/panel/panel.conf ] || cp "$HERE"/etc/panel.conf.example /opt/panel/panel.conf 2>/dev/null || true
ln -sf /opt/panel/panel.conf /etc/koxide/panel.conf

echo "== 重载 systemd"
systemctl daemon-reload

if [ "$RESTART" = "1" ]; then
  pkill -TERM -f "wl-present|kx-xvfb|kx-xorg" 2>/dev/null || true
  sleep 1
  if systemctl is-enabled panel-present >/dev/null 2>&1; then
    systemctl start panel-display 2>/dev/null || true
    for _ in $(seq 1 40); do [ -S /tmp/xdg/wayland-1 ] && break; sleep 0.5; done
    [ -S /tmp/xdg/wayland-1 ] && systemctl start panel-present 2>/dev/null || echo "警告：20 秒内未等到 /tmp/xdg/wayland-1"
  fi
  for u in panel-x-pipe panel-x-dma panel-xorg-present panel-touch-x; do
    systemctl is-enabled "$u" >/dev/null 2>&1 && systemctl restart "$u" 2>/dev/null || true
  done
fi

echo "== 自检"
[ -x "$PREFIX/bin/koxide-agent" ] && "$PREFIX/bin/koxide-agent" doctor || true
echo "安装完成；版本: $(cat "$HERE/VERSION" 2>/dev/null || echo unknown)"
