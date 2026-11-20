# 面板链路运维约定（2026-11-20）

## 启动顺序

1. Kodi（容器 200）先起：垫片初始化、占住小屏 CRTC、开 lease socket。
2. kiosk（容器 211）后起：取 lease、起 Xorg、Chromium。

反过来的话，Kodi 的 modeset 会抢到小屏 pipe，大屏留给 fbcon，出现“小屏 Kodi、大屏 PVE 登录”。

## Kodi 重启时会发生什么（已自动处理）

- 垫片随 Kodi 进程退出 → /opt/panel/lease.sock 被删除重建；
- launcher 通过 socket inode 变化检测到垫片重启 → 杀掉 Xorg → 退出 1；
- systemd（Restart=on-failure, RestartSec=5）拉起 panel-kiosk；launcher 重试 connect 最多 180s；
- 新垫片就绪 → 新 lease → 新 Xorg → Chromium 重开页面。实测 NRestarts=1，约 40 秒恢复。

## 垫片自检

渲染线程每 2 秒检查面板 connector 的 encoder 是否仍绑在自己的 CRTC 上；被抢占则重新 SetCrtc。

## 手工恢复顺序

    pct exec 211 -- systemctl stop panel-kiosk
    pct exec 200 -- systemctl restart kodi
    pct exec 211 -- systemctl start panel-kiosk