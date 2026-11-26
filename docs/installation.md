# 安装部署

本文把 KoXide 从零装起来：宿主准备 → Kodi 容器 → 显示容器 → 配置 → 验证。

## 部署形态

KoXide 的前提是 **PVE 宿主机 + 两个 LXC 容器**，不是单机单进程：

- GPU 与两块输出（电视 + 副屏）接在 **PVE 宿主**上，DRM 资源由宿主内核持有；
- **容器 A（Kodi）** 透传 `/dev/dri/cardN`，垫片在这里创建并分发 DRM lease；
- **容器 B（显示后端）** 透传同一个 `cardN` 与 `renderD128`，通过共享目录里的 socket 申请租约；
- 两侧必须共用**同一个内核**（LXC 满足，VM 不满足），因为 lease 是以 fd 形式跨进程传递的内核对象；
- 宿主目录（默认 `/srv/koxide/panel`）挂到两侧的 `/opt/panel`，socket 与配置都在这里。

详细的环境要求与原因见 [README 的"部署形态"与"适用环境"](../README.md#部署形态pve--lxc)。

### 实验环境的容器编号

文中容器编号沿用实验环境：

| 容器 | 角色 | 说明 |
|---|---|---|
| 200 | Kodi 主机 | 跑 Kodi，加载垫片 |
| 211 | X 后端 | `xvfb+pipe` / `xvfb+dma` / `xorg+lease` 三选一 |
| 212 | Wayland 后端 | sway + `wl-present` |

最小可用组合是「200 + 一个显示容器」。211/212 同时存在只是为了方便对比后端。

---

## 0. 前置检查

在 PVE 宿主机上确认：

```bash
# 内核支持 DRM lease
uname -r                              # 实验环境 7.0.14-26-pve
ls /dev/dri/                          # 需要 cardN（给 lease）与 renderD128（给 GBM）

# 面板（副屏）的连接器名字，后面要在 panel.conf 里填
for c in /sys/class/drm/card*/card*-*; do
  echo "$(basename $c) $(cat $c/status)";
done
```

实验环境里副屏是 `HDMI-A-1`，主屏是 `DP-2`。

> `cardN` 指的是面板所在的那块 DRM 设备。多卡机器请用 `udevadm info` 或 `xrandr --listproviders` 确认。

---

## 1. 宿主准备

### 1.1 共享目录

容器之间通过共享目录交换 socket 与资源：

```bash
mkdir -p /srv/koxide/panel
chmod 0775 /srv/koxide/panel
```

### 1.2 用脚本配置 LXC（推荐）

仓库内 `panel/koxide-lxc-setup` 可以幂等地完成：挂载共享目录、透传 DRM 设备、设置容器所需参数。

```bash
./koxide-lxc-setup --kodi 200 --display 212 --dir /srv/koxide/panel --check   # 先看会改什么
./koxide-lxc-setup --kodi 200 --display 212 --dir /srv/koxide/panel --apply   # 应用
```

回滚：`--revert`。

### 1.3 手动配置要点

如果不用脚本，等价的手工操作是：

1. 给 Kodi 容器和显示容器都挂共享目录：

   ```
   mp0: /srv/koxide/panel,mp=/opt/panel
   ```

2. 透传 DRM 设备（编号从 `dev0` 起，按现有配置顺延）：

   ```
   dev0: /dev/dri/renderD128,gid=104
   dev1: /dev/dri/card1,gid=104
   ```

   - Kodi 容器必须有 `cardN`（垫片要在这里创建租约）；
   - X 容器同时需要 `cardN`（Xorg/lease）与 `renderD128`（GBM）；
   - Wayland 容器需要 `cardN` 与 `renderD128`。

3. 重启容器让设备与挂载生效：`pct reboot 211` / `pct reboot 200`。

4. 容器内确认：

   ```bash
   ls -l /dev/dri/            # 能看到 cardN 与 renderD128
   df -h /dev/shm             # 建议 ≥ 512M（dma 之外的路径也可能用到）
   ```

---

## 2. 打包与安装组件

### 2.1 打包

```bash
./panel/koxide-package --from /srv/koxide/build --version 0.9.0 --out /srv/koxide/releases
```

产物是 `koxide-<version>.tar.gz`，包含 `bin/ lib/ units/ docs/ etc/ install.sh VERSION`。

### 2.2 安装到 Kodi 容器（200）

```bash
pct push 200 /srv/koxide/releases/koxide-0.9.0.tar.gz /tmp/koxide.tar.gz
pct exec 200 -- bash -c 'cd /tmp && tar xzf koxide.tar.gz && cd koxide-0.9.0 && ./install.sh'
```

`install.sh` 参数：

| 参数 | 作用 |
|---|---|
| `--graceful` | 覆盖前先 `koxide-ctl revoke` 归还租约（升级时推荐） |
| `--no-restart` | 只替换文件，不重启服务 |
| `--prefix DIR` | 安装前缀，默认 `/usr/local` |

### 2.3 安装到显示容器（211 / 212）

从构建目录直接推送（开发环境常用）：

```bash
./panel/koxide-install-client --target 212 --from /opt/lab/shim --restart
```

该脚本会检查必需文件（`libkoxide-panel.so`、`koxide-ctl`、`koxide-setup`、`koxide-check`、`kx-xvfb`、`kx-xorg`、`kx-xinject`）是否齐全，再做一次自检。

> `koxide-install-client` 必须在 **PVE 宿主机**上执行（它调用 `pct`）。

### 2.4 设置容器角色

显示容器需要知道自己是哪一类后端：

```bash
# Wayland 容器
pct exec 212 -- sh -c 'echo wayland > /etc/koxide/role'

# X 容器
pct exec 211 -- sh -c 'echo x > /etc/koxide/role'
```

`koxide-agent` 按角色与 `panel.conf` 里的 `backend` 决定启动哪套服务；角色不匹配时它只待命，不抢租约。

---

## 3. 写配置

配置文件是 `/etc/koxide/panel.conf`（指向 `/opt/panel/panel.conf`）。用 `koxide-setup` 生成最省事：

```bash
koxide-setup --list                  # 列出所有连接器与 EDID 名字
koxide-setup --ping HDMI-A-1 3 2     # 在指定连接器上闪 3 次、每次 2 秒，肉眼确认是哪块屏
koxide-setup --interactive           # 交互式选择副屏/主屏/分辨率并写入
```

写完后检查：

```bash
cat /etc/koxide/panel.conf
```

最小内容如下（字段含义见[使用手册的配置参考](manual.md#配置参考)）：

```ini
secondary_panel = HDMI-A-1
main_panel      = DP-2
panel_mode      = auto
osd_ms          = 3000
capture_fps     = 60
backend         = wayland       # wayland | xvfb | xvfb-dma | xorg
```

> `panel.conf` 被所有容器共享，改完需要在相关容器里重启对应服务。

---

## 4. 启动服务

### 4.1 Wayland 容器（212）

```bash
pct exec 212 -- systemctl enable --now panel-display    # sway
pct exec 212 -- systemctl enable --now panel-present    # wl-present（agent 名 wayland）
```

启动顺序很重要：**先让 sway 的 socket 真正可用**（`/tmp/xdg/wayland-1`），再起 presenter。只重启 `panel-present` 在 sway 已死时无效。

### 4.2 X 容器（211）

三个后端各自是一个单元，互斥：

| 单元 | 后端 | agent 名 |
|---|---|---|
| `panel-x-pipe` | xvfb+pipe | `xvfb-pipe` |
| `panel-x-dma` | xvfb+dma | `xvfb-dma` |
| `panel-xorg-present` | xorg+lease | `xorg-lease` |

公共前置：`panel-xvfb`（Xvfb :99，带 `-fbdir /tmp/xvfbdir`）、`panel-kiosk-x`（Chromium）、`panel-touch-x`（触摸注入）。

用选择器切换：

```bash
panel-x-backend pipe     # 停用其它两个，启用 Xvfb+Chromium+触摸+pipe
panel-x-backend dma
panel-x-backend xorg
panel-x-backend status
```

选择器会对选中的单元 `enable --now`、对其余 `disable --now`，因此**重启后只会自动拉起一个 X 后端**。

### 4.3 Kodi 容器（200）

垫片通过 `LD_PRELOAD` 注入 Kodi，安装脚本已经处理，重启 Kodi 即可生效：

```bash
pct exec 200 -- systemctl restart kodi
```

确认垫片工作正常：

```bash
pct exec 200 -- koxide-ctl status
```

期望看到 `panel : 0 (connected)`、分辨率、`lease : free/active` 与 `agents` 列表。

---

## 5. Kodi 插件与快捷键

插件 `script.koxide.switch` 提供两个快捷键：

| 快捷键 | 行为 |
|---|---|
| `Ctrl+Alt+S` | 弹出源列表（当前源带"（当前）"标记） |
| `Ctrl+Alt+Z` | 直接切到下一个源（轮转，不弹窗） |

安装：把 `panel/kodi/addon/script.koxide.switch` 复制到 Kodi 的 `addons` 目录，重启 Kodi 后在"插件"里启用一次（也可以用 JSON-RPC `Addons.SetAddonEnabled`）。

插件启动时会写 keymap 到 `addons/../userdata/keymaps/koxide.xml` 并触发一次 `reloadkeymaps`；键位可以在插件设置里改（`switch_key` / `cycle_key`）。

---

## 6. 触摸（可选）

宿主机上运行触摸桥：

```bash
systemctl enable --now panel-touch
```

它读取面板触摸设备（`evdev`）并 `EVIOCGRAB`，把 `x y state` 报文发到目标容器的 TCP 9500。目标地址：

```bash
systemctl edit panel-touch    # Environment=PANEL_TOUCH_HOST=192.168.2.212
```

显示容器里由 `panel-touch-x`（X 后端）或 `wl-inject`（Wayland 后端）监听 9500 并注入事件。

> `kx-xinject` 同一时刻**只服务一个客户端**：宿主桥已连接时，容器内再起的测试客户端会被排队而不是立即处理。

---

## 7. 验证

1. **垫片**：`koxide-ctl status` 里 `mode`/`connector` 正确，`agents` 至少有一个；
2. **切换**：`koxide-ctl switch <agent>` 后 `holder` 变成目标；
3. **画面**：切到某后端后，副屏显示该后端的内容；没有客户端时显示 PM5544 待机图；
4. **双向**：切回去要能在 1–2 秒内恢复；
5. **性能**：X 后端日志里应有 `stats flips=… (xx fps)`；空闲时不应持续刷帧统计。

---

## 8. 升级与卸载

升级（保留配置、归还租约）：

```bash
pct exec 200 -- bash -c 'cd /tmp && tar xzf koxide-new.tar.gz && cd koxide-* && ./install.sh --graceful'
```

卸载顺序建议：先停客户端（把租约还回去），再停 Kodi 的垫片：

```bash
pct exec 212 -- systemctl disable --now panel-present panel-display
pct exec 211 -- systemctl disable --now panel-x-pipe panel-x-dma panel-xorg-present
pct exec 200 -- systemctl restart kodi    # 去掉 LD_PRELOAD 后 Kodi 恢复独占
```

---

## 9. 安装期常见问题

| 现象 | 原因 | 处理 |
|---|---|---|
| `koxide-ctl status` 无输出 | 垫片没加载（Kodi 未重启或 preload 路径错） | 看 `/var/log/kodi-panel-shim.log` 是否有 `init` |
| 显示容器连不上 socket | 共享目录没挂载（容器内是独立 tmpfs） | `stat -c %d %i` 对比两侧是否同 inode |
| `open renderD128 failed` | 没透传 `renderD128` | 补 `dev` 项并重启容器 |
| `Xvfb` 起不来 | `/tmp/.X99-lock` 残留 | 启动脚本已 `rm -f` 锁文件；手工删一次即可 |
| Chromium 一启动就退出 | 用 `Type=simple` 跑，容器里退出被 systemd 认为失败 | 用 `kiosk-x.sh`（`setsid` + `wait`） |
| 切换后另一项从菜单消失 | 客户端让出租约时把控制连接也关了 | 已在 `wl-present`/`kx-xvfb` 修复；老版本需升级 |
