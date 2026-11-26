# 米家设备显示与控制：现成方案调研

目标：把 211 容器改造成“米家设备面板”——在副屏上显示设备状态，并能用触摸控制。

调研时间：2026-11-27。以下结论均来自各项目官方 README/文档。

---

## 一句话结论

现成方案分三档，**最贴合 211（LXC + Chromium kiosk + 触摸屏）的是 MiHex**：Go 单二进制、自带实时 Web 仪表盘、局域网直连优先、无需 Docker。

---

## 方案对比

| 方案 | 形态 | 本地控制 | 自带界面 | 资源占用 | 适合场景 |
|---|---|---|---|---|---|
| **MiHex** | Go 单二进制 + systemd | MiIO 局域网直连，失败降级云端 | ✅ 单页仪表盘（WebSocket 实时） | 极低 | 只做“看+控”面板 |
| **Home Assistant** + Xiaomi Home / hass-xiaomi-miot | Python（venv 或容器） | ✅ token 直连 | ✅ Lovelace（需 kiosk-mode） | 高（0.5–1 GB） | 要自动化、生态、长期演进 |
| **python-miio** | 库/CLI | ✅ 直连 | ❌ 需自己写页面 | 低 | 已有自研界面 |
| **Node-RED** + dashboard + miio 节点 | Node.js | ✅（走 miio 库） | ✅ dashboard | 中 | 偏流程编排 |
| **ioBroker / openHAB** | 各自生态 | ✅ 适配器 | ✅ | 高 | 已有生态积累 |

---

## 关键事实（来自官方文档）

### 本地控制需要 token

Home Assistant 的 Xiaomi Home 文档写明：

> Home Assistant retrieves the connection information and API token of your device, then connects to the device over your local network. You need the IP address and the 32-character API token.

即：**局域网直连 = 设备 IP + 32 位 token**。token 可从米家 App 数据库、`micloud` 类工具或 `mihex login`（米家云 OTP）获取。

### 设备覆盖度

- **hass-xiaomi-miot**（al-one，HACS）用 MIoT 协议规范自动接入，“目前已支持大部分小米米家智能设备”，支持**账号集成**与 **host/token 集成**，并有“自动 / 本地 / 云端”三种连接模式；旧版 miio、蓝牙、ZigBee 设备建议走云端模式。
- **XiaomiGateway3**（AlexxIT）用于**网关下的 Zigbee/BLE 子设备**本地接入；需要网关 token，部分固件版本还需要 key（README 列了各型号固件与所需信息对照表）。
- **MiHex** 支持 MiIO 直连、MQTT、Broadlink（红外/射频）、彩云天气、Ping/SSH、场景自动化；可按 MIoT 规格自动发现未声明设备（实验性）。

### 显示与触摸

- MiHex 内置 HTTP/WebSocket 服务器（默认端口 88，可设 Token/Basic 鉴权），单页仪表盘实时推送；
- Home Assistant 需 Lovelace + `kiosk-mode`（HACS 前端插件）隐藏侧栏，做成 kiosk；
- 211 已有 Chromium kiosk（`kiosk-x.sh` + `panel-kiosk-x.service`），把 URL 指过去即可。

---

## 推荐落地方案（211）

1. **装 MiHex**：单二进制放 `/usr/local/bin/mihex`，用 systemd 常驻；
2. **拿 token**：`mihex login`（米家云 OTP）自动取设备列表与 `localip`/`token`，写入 `mihex.yml`；
3. **配设备**：`mihex.yml` 里声明要显示的实体（灯、插座、传感器、空调等）与可选 MQTT；
4. **接显示**：把 `kiosk-x.sh` 的目标 URL 改成 `http://127.0.0.1:88/`；
5. **接切换**：MiHex 面板作为 `xvfb-pipe` 后端的内容源；Kodi 里 `Ctrl+Alt+Z` 轮转到 `xvfb-pipe` 即显示米家面板；
6. **触摸**：链路已就绪（宿主桥 → `kx-xinject` → XTest），面板点按即点击网页。

若后续需要“设备联动/自动化/多品牌”，再换成 Home Assistant（211 内 venv，或独立 LXC 跑容器），Lovelace 页面复用同一块屏。

---

## 需要确认的前提

| 问题 | 影响 |
|---|---|
| 局域网内有哪些米家设备、是否有网关 | 决定是直连、走网关，还是必须云端模式 |
| 211 是否能访问外网 | `mihex login`、MIoT spec 拉取需要；无外网则必须手工填 token |
| 设备是否支持本地 miot 协议 | 不支持的老设备需云端模式或网关 |
| 面板是否需要常亮/防烧屏 | 会影响仪表盘配色与刷新策略 |

---

## 参考链接

- Home Assistant Xiaomi Home 集成：https://www.home-assistant.io/integrations/xiaomi_miio/
- hass-xiaomi-miot：https://github.com/al-one/hass-xiaomi-miot
- XiaomiGateway3：https://github.com/AlexxIT/XiaomiGateway3
- python-miio：https://python-miio.readthedocs.io/
- MiHex：https://github.com/Yonsm/MiHex
- kiosk-mode：https://github.com/NemesisRE/kiosk-mode
