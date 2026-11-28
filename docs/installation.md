# 安装部署指南

本文介绍如何在 **PVE 宿主机 + LXC 容器** 环境中快速编译、部署、验证与升级 KoXide。

KoXide 提供宿主机统一命令行 `koxide`，将原本分散在宿主机与各容器的十余个手工步骤收口为 **3 条部署命令**，并支持 `--dry-run` 预演和 `--revert` 一键回滚。

---

## 0. 前置条件

在 PVE 宿主机上确认 GPU 与双屏均已识别：

```bash
ls /dev/dri/                          # 需存在 cardN 与 renderD128
for c in /sys/class/drm/card*/card*-*; do
  echo "$(basename "$c") $(cat "$c/status")"
done
```

示例环境（下文沿用此编号，实际部署时替换为你的容器 ID）：

| 容器 | 角色 | 容器内依赖 |
|---|---|---|
| `200` | Kodi + 垫片 | Kodi（GBM/DRM）、`libdrm2`、`zlib1g` |
| `212` | Wayland 显示源（推荐） | `sway`、`chromium`、`libdrm2`、`libwayland-client0` |
| `211` | X 显示源（可选对比） | `xvfb`（≥ 21.1 支持 `-fbdir`）、`chromium`、`xorg`、`libx11`、`libxext`、`libxdamage`、`libxtst`、`libgbm1`、`libdrm2` |

> 最小可用组合是 **1 个 Kodi 容器 + 1 个显示源容器**（推荐 Wayland）。

---

## 1. 获取二进制与宿主机 CLI

### 方式 A：源码编译（推荐在 Debian 12/13 容器内编译）

在带有编译依赖（`gcc make pkg-config wayland-scanner wayland-protocols libdrm-dev libx11-dev libxext-dev libxdamage-dev libxtst-dev libgbm-dev zlib1g-dev libwayland-dev`）的容器中执行：

```bash
make clean all
```

编译会在 `build/` 生成全部 12 个目标。在 **PVE 宿主机**准备部署目录并安装 `koxide` CLI：

```bash
mkdir -p /srv/koxide/build /srv/koxide/repo
# 将编译产物放入 /srv/koxide/build/，仓库内容放入 /srv/koxide/repo/
install -m 0755 /srv/koxide/repo/panel/koxide /usr/local/bin/koxide
install -m 0755 /srv/koxide/repo/panel/koxide-regression /usr/local/bin/koxide-regression
install -m 0755 /srv/koxide/repo/panel/koxide-package /usr/local/bin/koxide-package
```

### 方式 B：离线发布包

在宿主机打包以便分发或备份：

```bash
koxide-package --from /srv/koxide/build --version 1.0.0 --repo /srv/koxide/repo --out /srv/koxide/releases
```

生成 `koxide-1.0.0.tar.gz` 及 `.sha256`，解压后也可在单容器内直接执行 `./install.sh`（参见文末附录）。

---

## 2. 三步一键部署（在 PVE 宿主机执行）

> 所有 `koxide deploy` 命令都支持先加 `--dry-run` 查看将要修改的 LXC 挂载、设备与服务，确认无误后再去掉 `--dry-run` 执行。

### 第一步：部署 Kodi 容器

```bash
koxide deploy kodi --ct 200 --dry-run   # 预演
koxide deploy kodi --ct 200             # 正式部署
```

该命令会自动完成：
1. 自动探测主 GPU（`/dev/dri/cardN`）与共享目录（默认 `/srv/koxide/panel` → `/opt/panel`），缺失时自动 `pct set` 挂载；
2. 建立 `koxide` 组、`/var/log/koxide/` 目录及 `/etc/logrotate.d/koxide` 轮转策略；
3. 推送 `libkoxide-panel.so`（含兼容软链 `libpanelhook50.so`）、`koxide-ctl`、`koxide-setup`、`koxide-check`、`koxide-selftest`、`koxide-bench` 与 PM5544 待机图；
4. 写入 `/etc/systemd/system/kodi.service.d/koxide.conf`（配置 `LD_PRELOAD`、`KOXIDE_CONF` 与启动前主屏检查 `ExecStartPre=/usr/local/bin/koxide-check`）；
5. 安装 Kodi 切源插件 `script.koxide.switch` 与默认键位 `koxide.xml`；
6. 若 `/opt/panel/panel.conf` 尚不存在且处于交互终端，自动启动 `koxide-setup --interactive` **同时点亮全部屏幕并显示大号数字编号**，一键选定副屏与主屏；
7. 重启 Kodi 并等待垫片就绪。

> 如需事后重新认屏或更换显示器，随时在宿主机执行 `koxide setup --kodi 200`。

### 第二步：部署显示源容器

每个显示源容器拥有独立的 `/etc/koxide/display.conf`，分辨率自动跟随副屏当前模式，无需手写分辨率或修改 systemd 单元：

```bash
# Wayland 源（推荐，60fps 零拷贝）
koxide deploy display --ct 212 --backend wayland --url http://127.0.0.1/panel/index.html --scale 2

# X 源（可选：xvfb-pipe | xvfb-dma | xorg-lease）
koxide deploy display --ct 211 --backend xvfb-pipe --url http://127.0.0.1:8899/
```

常用参数：

| 参数 | 默认值 | 说明 |
|---|---|---|
| `--backend` | `wayland` | `wayland` / `xvfb-pipe` / `xvfb-dma` / `xorg-lease` |
| `--name` | 同 `--backend` | 注册到 Kodi 菜单中的源名称（同后端多容器时可自定义，如 `ha-panel`） |
| `--url` | 保留已有值或默认页 | 面板打开的网页地址 |
| `--scale` | `2` | Wayland / 网页 DPI 缩放倍率 |
| `--fps` | `auto` | `auto` 跟随 `panel.conf`，或指定整数帧率 |
| `--mode` | `auto` | `auto` 自动读取面板分辨率，或固定 `WxH` |

命令完成后会自动等待新源注册到 Kodi 垫片并汇报在线状态。

### 第三步：部署自动路由触摸桥（可选）

如果副屏带触摸屏，在 PVE 宿主机执行一条命令即可启用：

```bash
koxide deploy touch --kodi 200
```

- 触摸桥自动发现并 `EVIOCGRAB` 触摸设备，避免触摸误操作 Kodi；
- 每 0.5 秒直接查询 `/opt/panel/lease.sock` 的当前活跃持有者，自动将事件路由到 `/opt/panel/touch-<源名>.sock`（X 后端为 `touch-x.sock`）；
- **全程无需填写容器 IP**，切源时触摸自动跟随目标容器。

> 若 Kodi 容器透传了整个 `/dev/input`，建议在容器配置中用 `/dev/null` 屏蔽副屏触摸对应的 `eventX` 节点，防止触摸输入进入 Kodi。

### 第四步：部署跨容器 HTTP 控制接口（可选，供网页/Home Assistant 切源）

```bash
# 未指定 --allow 时默认仅监听 127.0.0.1（仅本机可访问）
# 如需允许 PVE 局域网/容器访问，显式指定可访问网段：
koxide deploy api --allow 192.168.2.0/24
```

- 零第三方依赖，直接通过 `/opt/panel/lease.sock` 与垫片通信；
- 内网免鉴权，但**强制校验客户端 IP 属于 `--allow` 配置的 CIDR 网段**；
- 内置 Web 调试台（`http://<PVE_IP>:8790/`），提供实时状态、点击切源、轮转与待机调试。

---

## 3. 启用 Kodi 快捷键插件

`koxide deploy kodi` 已自动把 `script.koxide.switch` 和默认键位写入 `/root/.kodi/`。首次使用时只需在 Kodi 界面「插件 → 我的插件 → 程序插件」中启用一次 `KoXide 副屏切换`（或通过 Kodi JSON-RPC 启用）：

- `Ctrl+Alt+S`：弹出副屏源选择菜单；
- `Ctrl+Alt+Z`：直接轮转切换到下一个源。

键位可在插件设置中自定义。

---

## 4. 一键体检与验收

```bash
# 全链路健康检查（共享目录 inode、0660 权限、垫片、各显示容器 doctor、触摸桥）
koxide doctor

# 查看宿主机 DRM 输出、垫片租约、触摸路由与共享套接字
koxide status

# 命令行切源并等待确认上屏
koxide switch xvfb-pipe --wait 5
koxide switch wayland --wait 5

# 运行全套自动化回归（主屏零中断、双向切源零泄漏、F1/F4/F7/F8 超时回退、触摸自动路由）
koxide test
```

---

## 5. 升级与回滚

### 平滑升级

将新版本产物放入 `/srv/koxide/build` 并更新 `/srv/koxide/repo` 后，在宿主机一条命令升级全部节点（保留各容器原有的 `display.conf` URL/名称/缩放设置）：

```bash
koxide upgrade --kodi 200 --display 211,212 --graceful
```

`--graceful` 会在升级前先归还租约（副屏切至 PM5544 待机图），升级后自动运行 `koxide doctor`。

### 回滚 / 卸载

按「触摸 → 显示源 → Kodi」顺序一键回滚：

```bash
koxide deploy touch --revert
koxide deploy display --ct 212 --revert
koxide deploy display --ct 211 --revert
koxide deploy kodi --ct 200 --revert
```

执行 `deploy kodi --revert` 后会移除 `kodi.service.d/koxide.conf` 并重启 Kodi，Kodi 立即恢复原生独占模式。

---

## 6. 附录：单容器离线安装与手工挂载对照

### 6.1 使用发布包单容器安装

若需在无法访问 `/srv/koxide/build` 的容器内离线安装：

```bash
pct push 200 koxide-1.0.0.tar.gz /tmp/koxide.tar.gz
pct exec 200 -- bash -c 'cd /tmp && tar xzf koxide.tar.gz && cd koxide-1.0.0 && ./install.sh --graceful'
```

### 6.2 LXC 手工挂载与设备要点（`koxide deploy` 已自动处理）

- 共享目录：`mp0: /srv/koxide/panel,mp=/opt/panel`（宿主机与各容器内 `/opt/panel/lease.sock` 的 `stat -c "%d:%i"` 必须一致）；
- Kodi 容器 GPU：`dev0: /dev/dri/card1,gid=104`；
- 显示源容器 GPU：`dev0: /dev/dri/card1,gid=104`、`dev1: /dev/dri/renderD128,gid=104`；
- `/dev/shm` 建议 ≥ 512M。
