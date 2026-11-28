# KoXide

在**完全不影响 Kodi 电视输出**的前提下，给 PVE 宿主机再接一块副屏，并把副屏交给其他 LXC 容器自由驱动。

Kodi 照常认为自己只有一个屏幕——电视；副屏被 `LD_PRELOAD` 垫片隐藏起来，通过内核 **DRM lease** 分发给任意显示后端（Wayland/sway、Xvfb、Xorg），多个显示源之间一键热切换，**电视播放与副屏触摸全程不中断**，且无需修改 Kodi 源码或重启 Kodi。

---

## 核心特性

- **主屏零干扰**：垫片（`libkoxide-panel.so`）拦截 Kodi 的 DRM 枚举，仅隐藏副屏连接器；电视分辨率、刷新率与播放完全不受影响。
- **四种可热切换后端**：

  | 后端 | 说明 | 实测帧率（2048×1536） |
  |---|---|---|
  | `wayland`（推荐） | sway headless + `wl-present`（dma-buf 零拷贝直出） | 60 fps |
  | `xvfb-pipe` | Xvfb `-fbdir` + XDamage 脏区直读搬运 | 57–60 fps |
  | `xvfb-dma` | Xvfb + GBM dma-buf 线性扫描输出 | 58 fps |
  | `xorg-lease` | 直接把 lease fd 交给 `Xorg -masterfd`（非会话保持） | 上界 60 Hz |

- **宿主机 3 条命令一键部署**：统一的 PVE 宿主机入口 `koxide` 自动完成共享目录挂载、DRM 透传、`kodi.service.d/koxide.conf` 注入、Kodi 插件部署、动态分辨率适配与自动路由触摸桥，支持 `--dry-run` 与 `--revert`。
- **触摸零配置自动随源路由**：宿主触摸桥直接查询 `lease.sock` 的当前持有者，将触摸事件自动路由至共享目录的 `touch-<源名>.sock` / `touch-x.sock`（`0660 root:koxide` + `SO_PEERCRED` 校验），切源即跟随，无需手填容器 IP。
- **同时点亮编号认屏**：`koxide setup` 一次点亮全部已连接屏幕并显示大号数字编号，抬头一眼确认主屏与副屏。
- **故障安全与自愈**：切源超时自动标记 `[invalid]`、展示 `NO SIGNAL` 并自动回退原源；无可用源时自动展示 PM5544 待机测试图；支持副屏热插拔自动恢复。

---

## 架构概览（PVE + LXC）

```
┌───────────────────── PVE 宿主机（内核持有 DRM 资源）────────────────────────┐
│  GPU（i915）── TV（主屏，Kodi 独占驱动）                                     │
│        └────── 副屏（面板，由当前活跃显示源通过 DRM lease 独占驱动）            │
│                                                                           │
│  panel-touch.py（EVIOCGRAB 触摸设备，查询 lease.sock 自动路由到活跃源 socket） │
│        │                                                                  │
│  /srv/koxide/panel ──► /opt/panel   共享目录：lease.sock / panel.conf /    │
│        ▲                              ▲       touch-<源名>.sock           │
│        │ mp0                          │ mp0                               │
│  ┌─────┴──────────────┐      ┌────────┴──────────────────────┐            │
│  │ LXC 200（Kodi）     │      │ LXC 212（Wayland）/ 211（X）   │            │
│  │  kodi.bin          │      │  /etc/koxide/display.conf     │            │
│  │   └ libkoxide-panel│◄────►│  sway + wl-present + wl-inject│            │
│  │     · 隐藏副屏      │socket│  或 Xvfb/Xorg + kx-xvfb/xorg  │            │
│  │     · DRM 租约服务  │      │     + kx-xinject              │            │
│  │     · PM5544/OSD   │      │  动态跟随面板分辨率            │            │
│  └─────┬──────────────┘      └────────┬──────────────────────┘            │
│        │ /dev/dri/cardN               │ /dev/dri/cardN + renderD128       │
└───────────────────────────────────────────────────────────────────────────┘
```

---

## 快速上手（PVE 宿主机 3 步部署）

编译并把产物放到 `/srv/koxide/build`（或使用发布包），在 PVE 宿主机安装 `/usr/local/bin/koxide` 后：

```bash
# 1. 部署 Kodi 容器（自动挂共享目录/GPU、写 systemd drop-in、装插件、首次交互认屏）
koxide deploy kodi --ct 200

# 2. 部署一个或多个显示源容器（分辨率自动匹配面板）
koxide deploy display --ct 212 --backend wayland --url http://127.0.0.1/panel/index.html
koxide deploy display --ct 211 --backend xvfb-pipe --url http://127.0.0.1:8899/

# 3. 部署宿主机自动路由触摸桥（可选，免填容器 IP）
koxide deploy touch --kodi 200

# 4. 部署跨容器 HTTP 控制接口与内置调试台（可选，按 CIDR 网段放行）
koxide deploy api --allow 192.168.2.0/24

# 一键体检与验证
koxide doctor
koxide status
koxide switch xvfb-pipe --wait 5
koxide test
```

> 以上所有 `deploy` 命令均支持 `--dry-run` 预演与 `--revert` 一键回滚。

---

## 适用环境

- **宿主机**：PVE 8/9，Linux 内核支持 `DRM_IOCTL_MODE_CREATE_LEASE`（实测 PVE 9 + `7.0.x` + `i915`）；同一块 GPU 同时接电视与副屏。
- **容器**：LXC（非 VM，因为 DRM lease 通过内核 fd 跨进程传递）。
- **不适用**：VM 或跨主机部署、单屏主机、主副屏分属不同 GPU。

---

## 文档

- [安装部署指南](docs/installation.md)：从编译/打包到 3 命令一键部署、升级与回滚；
- [使用与运维手册](docs/manual.md)：配置项、全部命令、四种后端、触摸路由、日志排障与性能基线。

---

## 项目状态

已在实机环境（PVE 9 + `i915`，主屏 `DP-2 3840×2160@60`，副屏 `HDMI-A-1 2048×1536@60` + `wch.cn TouchScreen`）完成端到端验证：

- `koxide doctor` 全项通过；
- `koxide test` 自动化回归 `PASS=35 FAIL=0`（覆盖主屏零中断、双向热切换零 FD/SHM 泄漏、0 次 `PageFlip failed`、T2/T4/T8 协议健壮性、F1/F4/F7/F8 超时与失败自动回退、触摸桥零中断与 `wayland ↔ xvfb-pipe` 自动随源路由）。
