#!/bin/bash
# install.sh — 在目标容器内安装 KoXide 组件（解包后执行）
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
systemctl stop koxide-agent 2>/dev/null || true
systemctl stop panel-present panel-x-pipe panel-x-dma panel-xorg-present 2>/dev/null || true

echo "== 备份旧文件到 /var/backups/koxide"
BK=/var/backups/koxide/$(date +%Y%m%d-%H%M%S)
mkdir -p "$BK"
[ -e "$PREFIX/lib/libpanelhook50.so" ] && cp -a "$PREFIX/lib/libpanelhook50.so" "$BK"/ 2>/dev/null || true
for f in "$HERE"/bin/*; do [ -e "$f" ] || continue; b=$(basename "$f"); [ -e "$PREFIX/bin/$b" ] && cp -a "$PREFIX/bin/$b" "$BK"/ 2>/dev/null; done

echo "== 安装文件到 $PREFIX"
mkdir -p "$PREFIX/bin" "$PREFIX/lib" /usr/share/koxide /etc/systemd/system /etc/koxide /var/log/koxide
install -m 0755 "$HERE"/bin/* "$PREFIX/bin/"
for f in "$HERE"/bin/*; do b=$(basename "$f"); [ -s "$PREFIX/bin/$b" ] || { echo "错误：empty after install: $b" >&2; exit 1; }; done
install -m 0644 "$HERE"/lib/libkoxide-panel.so "$PREFIX/lib/libpanelhook50.so"
[ -e "$HERE/assets/pm5544_4k.rgb.gz" ] && install -m 0644 "$HERE/assets/pm5544_4k.rgb.gz" /usr/share/koxide/
[ -d "$HERE/units" ] && install -m 0644 "$HERE"/units/*.service /etc/systemd/system/

echo "== 配置"
mkdir -p /opt/panel
[ -e /opt/panel/panel.conf ] || cp "$HERE"/etc/panel.conf.example /opt/panel/panel.conf 2>/dev/null || true
ln -sf /opt/panel/panel.conf /etc/koxide/panel.conf

echo "== 重载 systemd"
systemctl daemon-reload

if [ "$RESTART" = "1" ]; then
  echo "== 清理遗留 presenter"
  pkill -TERM -f "wl-present|kx-xvfb|kx-xorg" 2>/dev/null || true
  sleep 1

  echo "== 启动"
  if systemctl is-enabled koxide-agent >/dev/null 2>&1; then
    systemctl start koxide-agent
  elif [ -f /etc/koxide/role ] && [ "$(cat /etc/koxide/role)" = "wayland" ]; then
    systemctl start panel-display 2>/dev/null || true
    for i in $(seq 1 40); do
      [ -S /tmp/xdg/wayland-1 ] && break
      sleep 0.5
    done
    if [ -S /tmp/xdg/wayland-1 ]; then
      systemctl start panel-present 2>/dev/null || true
    else
      echo "警告：20 秒内未等到 /tmp/xdg/wayland-1，跳过 panel-present"
    fi
  fi
fi

echo "== 自检"
[ -x "$PREFIX/bin/koxide-agent" ] && "$PREFIX/bin/koxide-agent" doctor || true
echo "安装完成；版本: $(cat "$HERE/VERSION" 2>/dev/null || echo unknown)"
