# KoXide 副屏协商协议 v1 草案

本文用于通过真机选路以后的产品实现。阶段一探针可以仅实现单次 fd 传递和测试指令。实际发布时仅公布验证通过的后端、显示模式和同步方式。

## 配置和启动

PRELOAD 库在 Kodi 已选定物理 DRM 设备、可读取拓扑时解析配置。可用一个环境变量传配置路径，例如 `KODI_DISPLAY_CONFIG`。首次运行验证配置的资源映射，记录清晰的屏幕别名和策略。以下数值是示例，家中以实际 PCI 地址、接口、用户组及显示器能力替换。

```json
{
  "version": 1,
  "socket_path": "/run/kodi-displays/control.sock",
  "primary": {"gpu_pci": "0000:00:02.0", "connector": "HDMI-A-1"},
  "secondary": [
    {"output_id": "desk", "gpu_pci": "0000:00:02.0", "connector": "HDMI-A-2",
     "allowed_clients": ["work", "media"]}
  ]
}
```

`primary` 用于约束 Kodi 选择主屏，副屏允许表只分配主屏以外的资源。可按部署为 connector 补充显示器 EDID 指纹匹配。同型号重复、EDID 缺失或物理端口变化时，不能只凭 EDID 认领设备。持久标识使用配置别名，KMS object ID 在每次重新探测后解析。冲突屏幕标成 `UNAVAILABLE`，其他能安全识别的输出继续服务。

客户端连接共享目录中的路径型 `AF_UNIX/SOCK_SEQPACKET` 端点。插件在批准具体占用后创建或导出该授权的内核资源。使用受限目录/socket 权限，并把实际对端凭据映射到配置身份。若不同容器在宿主上呈现相同凭据，可使用各自受权限约束的接入目录或明确的部署身份绑定。`HELLO.client_id` 用作名称，授权依据来自已验证的连接身份。[Unix socket 凭据与 fd 传递](https://man7.org/linux/man-pages/man7/unix.7.html)

## 屏幕和授权的身份

| 字段 | 含义 |
| --- | --- |
| `instance_id` / `session_id` | 分别标识本次插件运行和本次已认证连接。Kodi 重启及客户端重连均能识别之前的会话。 |
| `output_id` / `topology_rev` | 配置别名及本次实例的拓扑修订号。连接、模式集合或资源匹配变化时修订号递增。 |
| `grant_id` / `generation` | 单次批准与该屏占用代次。每次新占用产生新标识。撤销中的旧代次仅用于收尾。 |
| `request_id` | 在连接内唯一。相同 ID 与相同请求重试返回原有的有效结果。同 ID 不同内容拒绝。 |
| `mode_id` | 当前拓扑内的模式标识，同时给出宽、高、刷新率（毫赫兹）、首选位、隔行等标志。保留实际时序标识，避免混淆 59.94 Hz 和 60 Hz。 |
| `pool_id` / `slot` / `frame_seq` | 路线 C 的池、槽和递增帧序号。A、B 的每帧翻页在客户端本地处理。 |

每个包是一条 UTF-8 JSON 控制消息，附属 fd 与同一包一起 `sendmsg/recvmsg`。描述清单按索引把角色映射到实际收到的 fd。检查协议版本、消息/控制数据截断（`MSG_TRUNC`、`MSG_CTRUNC`）、数量、角色、索引和布局。协议无效或授权过期时，接收方关闭该包已经收到的全部 fd。客户端对重复 `GRANTED` 去重，并关闭多余引用。服务端只可重发仍归同一连接的同一授权，过期请求回复 `STALE_GRANT`。

## 正常会话

| 顺序 | 发起 → 接收 | 消息与行为 |
| --- | --- | --- |
| 1 | 客户端 → Kodi | `HELLO` 提供支持的版本、名称和可用后端。 |
| 2 | Kodi → 客户端 | `WELCOME` 选定版本，分配 `instance_id/session_id`。紧接着发 `OUTPUTS`，列出各副屏状态、尺寸、模式列表、当前/首选模式、可申请的后端和 `topology_rev`。客户端也可主动 `ENUMERATE`。 |
| 3 | 客户端 → Kodi | `ACQUIRE` 指明屏幕、mode、后端、拓扑修订号和请求 ID。 |
| 4 | Kodi → 客户端 | 在同一屏幕上原子预留。批准回 `GRANTED`，携带代次和 fd 描述。拒绝回 `DENIED`。同一资源组合冲突的其他屏幕也参与排他判断。 |
| 5 | 客户端 ↔ Kodi | A/B 核验 lease 并开始呈现，第一帧翻页成功后发送 `STARTED`。C 填空闲槽、发 `FRAME_READY`，Kodi 完成首次翻页后发送 `PRESENTED`。插件据此进入 `ACTIVE`，广播 `OUTPUT_CHANGED`。 |

`DENIED` 的原因至少区分 `BUSY`、`NOT_ALLOWED`、`DISCONNECTED`、`STALE_TOPOLOGY`、`UNSUPPORTED_MODE`、`UNSUPPORTED_BACKEND` 和 `RESOURCE_UNAVAILABLE`。握手没有共同版本时回复 `UNSUPPORTED_VERSION` 后结束连接。分配过程部分成功时，插件须释放已经取得的资源，再根据实际状态发布是否可申请。

## 每条路线实际交付什么

| 路线 | `GRANTED` 的 fd | 客户端及 Kodi 的运行职责 |
| --- | --- | --- |
| A · `xorg-masterfd` | 一个 `drm_lease` fd。可附租出的 KMS 对象清单用于核验 | 启动器只把该 fd 交给目标 Xorg。由 Xorg 选模式并翻页。Kodi 维护归属、监控拓扑与回收。 |
| B · `xvfb-client-kms` | 一个 `drm_lease` fd | 客户端本地分配 BO、创建 FB、衔接 Xvfb、等待副屏事件并翻页。抓屏和填充的本地 fd 无需跨 LXC。 |
| C · `xvfb-kodi-kms` | 一组 `dma_buf` fd 和像素布局 | Kodi 保留 KMS 权限。客户端按下发的空闲槽写入，同步完成后发消息。Kodi 翻页并归还被替换的旧槽。 |

C 的授予包示意如下。附属数据中实际传两个 fd，序号 0、1 仅为本包内索引。`modifier` 用十六进制字符串完整保存 64 位值，示例是已明确查询到的线性布局。示例中的新池均未被显示硬件读取，已在途或正在扫描的槽须从 `free_slots` 排除。

```json
{
  "type": "GRANTED", "request_id": "r7", "instance_id": "k1", "session_id": "s3",
  "output_id": "desk", "topology_rev": 4, "mode_id": "m2",
  "grant_id": "g9", "generation": 9, "backend": "xvfb-kodi-kms",
  "pool_id": "p9", "fd_roles": ["dma_buf", "dma_buf"], "sync": "cpu-write-complete",
  "width": 1920, "height": 1080, "fourcc": "XR24", "modifier": "0x0000000000000000",
  "slots": [
    {"slot": 0, "planes": [{"fd_index": 0, "offset": 0, "stride": 7680}]},
    {"slot": 1, "planes": [{"fd_index": 1, "offset": 0, "stride": 7680}]}
  ],
  "free_slots": [0, 1]
}
```

C 的 `FRAME_READY` 携带本次会话、输出、授权、代次、池、槽和帧序号。若协商 GPU 显式同步，再附该帧有效的 `sync_file`。首次 `PRESENTED` 确认已经显示。后续 `BUFFER_RELEASED` 明确归还哪个旧槽。重复或陈旧的就绪包、重复提交已在途的槽均不可覆盖当前显示。只在确定设备不再读取时回收槽。没有新帧时可以维持当前扫描。

## 收回、改派和恢复

插件按每一输出串行处理状态 `ABSENT → FREE → RESERVED → ACTIVE → REVOKING`。回收完成后回到 `FREE` 或 `ABSENT`。无法确认旧控制权或在途缓冲时转到 `RECOVERING`。配置冲突使用 `UNAVAILABLE`。不同输出只要物理资源无冲突即可独立处理。

| 事件 | 时序与完成条件 |
| --- | --- |
| 自愿归还 | 客户端发 `RELEASE_REQUEST`。Kodi 进入 `REVOKING`，发 `REVOKE_NOTICE`。旧方停止新帧并以 `QUIESCED` 报告在途状态。Kodi 核实后回 `REVOKED`，广播可用状态。 |
| Kodi 决定从甲改派给乙 | Kodi 给甲发 `REVOKE_NOTICE(reason=preempted, timeout_ms)`。此时乙只得到等待/忙碌结果。A/B 由出租方调用 `drmModeRevokeLease()`，或确认合作释放后旧租约已经消失，并确认在途提交不再影响接替方。C 拒绝旧代次并退役旧池。随后才处理乙的新 `ACQUIRE`。 |
| 旧方超时、进程退出或 socket EOF | EOF 或 `QUIESCED` 都只表示控制侧状态。子进程仍可能持有 lease，进程也可能保留 DMA-BUF 映射。到期执行相应路线的强制回收，核验失败进入 `RECOVERING`。旧方重连必须重新握手。 |
| 拔线、改接另一屏或模式集合变化 | 插件监听 DRM/udev 拓扑事件、重新探测并更新 `topology_rev`。发 `OUTPUT_CHANGED` 并终止已不再有效的授权。停止等待永远不会再来的 vblank，保留需要隔离的资源。重新识别后发新枚举。旧 `mode_id` 和旧 fd 不得自动恢复占用。 |
| 首帧失败或迟迟未开始 | `RESERVED` 也有启动期限。客户端报 `START_FAILED` 或计时到期后走同一回收路径，再唤醒等待中的申请方。 |
| Kodi 重启或失去 DRM master | 停止新授予。重新取得有效 master 后读真实拓扑并确认旧资源的状态。新实例广播新 `instance_id`，要求重新握手与申请。原会话如何恢复按真机等级记录。 |

期限用接收侧单调时钟按协商的相对毫秒数计时。记录控制事件、请求 ID、授权代次、期望与实际 mode、最后成功帧及撤销结果。生产采样频率以不干扰 Kodi 主屏为准。

## 协议验收示例

- 同时提交两次 `ACQUIRE`，只有一个客户端取得有效授权。获准客户端重试原请求不创建第二个 lease。首帧失败后资源可重新申请。
- 甲被改派、乙已开始显示时，再注入甲旧代次的 `FRAME_READY`。乙的画面和帧序号继续前进。C 中甲继续写旧映射也无法改写乙的 BO。
- 拔线时正有未完成翻页。控制通道仍能回答枚举，主屏继续播放。重插后新申请、模式选择和第一帧均有新标识。
- 主屏播放时切换视频刷新率或 Kodi 重建输出。核对副屏的独立模式、租约与实际图像，记录确需重新协商的情形。
