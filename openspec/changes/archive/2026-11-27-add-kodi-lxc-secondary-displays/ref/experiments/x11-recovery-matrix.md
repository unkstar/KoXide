# KoXide 副屏失联后的 X Server 恢复实验

这是后端选择前的实验协议。甲、乙代表两个 LXC 客户端。A、B、C 代表三条技术路线。每条具备条件的路线至少跑一次正常切换、超时强撤、热插拔和重新授权。对入选路线跑完下表并重复高风险切换。实验结论由实际记录产生。

## 观察三件独立的事

| 观测面 | 采什么 | 判读 |
| --- | --- | --- |
| 原有 X 会话 | X Server PID、老连接上的往返、原窗口 XID 与随机标记、窗口里的帧号 | 证明切回后同一个应用恢复。另开 `xdpyinfo` 只证明可以建立新连接。 |
| 实际副屏 | connector/CRTC、选择和当前 mode、KMS 返回与完成事件，以及人眼/录像可识别的来源和帧号 | 窗口计数器在走而 HDMI 卡住时，定位到抓图或呈现链。主屏另用独立变化画面观测。 |
| 归属与进程 | 授权代次、控制端、X Server、呈现进程各自 PID、撤销/关闭动作、最后一次成功的提交和 fd 数量 | 控制连接关闭、租约撤销、进程结束、旧 DMA-BUF 的最后一个引用释放，分别记时。 |

所有时间以同一宿主单调时钟或经校准的时间戳关联。操作前写明该轮观察期限，例如 X11 往返 2 秒、合作回收 3 秒、重新申请至首帧 10 秒。它们是首轮实验建议，应结合基线和显示器重新锁定信号的时间解释。由独立观察进程执行超时。保留卡住的 PID 和最后操作，再进行恢复尝试。每个普通事件后至少让甲再次申请同一屏并实际显示一张新帧。

## 原连接哨兵

可复用已有 X11 测试应用，或者在装有 `python3-xlib` 与 `fixed` 字体的客户端使用下列小探针。分别在甲、乙的目标 `DISPLAY` 下，用 `python3 -u x11_session_probe.py A` 和 `python3 -u x11_session_probe.py B` 启动。记录 stdout。脚本一直使用同一个 X 连接，从原窗口读回随机标记。这一步也强制一次服务端往返。观察程序不要自动重启探针或替它重连。

```python
import os
import secrets
import sys
import time
from Xlib import X, Xatom, display

source = sys.argv[1]
conn = display.Display()
screen = conn.screen()
win = screen.root.create_window(
    24, 24, 560, 100, 0, screen.root_depth, X.InputOutput, X.CopyFromParent,
    background_pixel=screen.black_pixel,
)
nonce = secrets.token_hex(8).encode("ascii")
tag = conn.intern_atom("_KODI_DISPLAY_PROBE_NONCE")
win.change_property(tag, Xatom.STRING, 8, nonce)
win.set_wm_name("Kodi display probe " + source)
font = conn.open_font("fixed")
if font is None:
    raise RuntimeError("Core font 'fixed' unavailable")
gc = win.create_gc(foreground=screen.white_pixel, font=font.id)
win.map()
conn.sync()

seq = 0
while True:
    seq += 1
    label = f"{source} {nonce.decode('ascii')} frame {seq}"
    win.clear_area()
    win.draw_text(gc, 12, 52, label.encode("ascii"))
    reply = win.get_full_property(tag, Xatom.STRING)
    if reply is None or bytes(reply.value) != nonce:
        raise RuntimeError("Original window state lost")
    print(time.monotonic_ns(), os.getpid(), hex(win.id), label, flush=True)
    time.sleep(0.25)
```

字体和更新频率只服务于肉眼观测。测 60 Hz 等帧时序时另用实际应用或 Present 测试客户端。该哨兵的 4 Hz 文本更新不能用来测屏幕刷新率。

## 事件矩阵

| 编号 | 对同一个起点实施的动作 | 必须记录的结论 |
| --- | --- | --- |
| E0 首帧与对照 | 甲取得副屏，显示甲的标记。保留一个故意停止翻页的对照。 | X11 往返、可见帧和设备事件能够独立区分。Kodi 主屏持续正常。 |
| E1 合作归还 | 甲保持 X 应用打开，自愿归还。授权乙，再由乙归还并让甲重新申请。 | 原窗口是否保留，回到甲时首个新帧耗时，原 X Server/呈现进程是否需要重建。 |
| E2 Kodi 主动改派 | 甲不主动释放，由 Kodi 指定乙占用。先测正常应答，再让甲的控制助手不应答，同时让原 X 进程或旧映射持有者继续存活。 | 期限到达后能否强制收回，乙能否独占后继续呈现，旧方是否仍在尝试提交，甲能否再次加入。 |
| E3 热拔插 | 在空闲与有翻页在途时分别拔副屏，重插原屏。若有条件，换到不同可用 mode 的显示器。 | 如何检测失联、最后一次 vblank/flip、旧等待是否有界、新模式和新授权是否生效，主屏是否受影响。没有替换屏时单独标明此变体未测。 |
| E4 控制连接与进程分离 | 只断开控制 socket，让 Xorg/Xvfb 继续运行。再单独结束启动器或呈现桥，最后重启呈现桥并申请。 | 记录谁还持有 fd。能否只恢复桥或控制连接，原桌面是否还能往返与绘制。 |
| E5 源 X Server 自身退出 | 在专用测试会话中单独结束 X Server，再建立新会话及新申请。 | 原 X 连接丢失是这次注入故障的预期，重点验证插件不会留永久占用、新会话能显示、另一容器能获准。 |
| E6 Kodi 重启 | 保持源 X 应用和旧 fd 持有者运行，在受控时间重启 Kodi 并等待它重新取得物理设备。 | 新实例能否识别资源、拒绝旧代次、让甲/乙重新加入。记录哪些 X 应用得以保留。 |
| E7 竞争与迟到 | 并发申请同一屏，快速甲 → 乙 → 甲。延迟投递一条旧消息。C 额外保留旧映射并再次写入旧页。 | 每轮仅一个可用授权，旧帧不影响新画面。检查 fd 数量与回收状态是否随轮次持续增长。 |
| E8 主屏与模式变化 | 主屏正常播放并切换实际支持的播放模式，副屏持续显示计数器。再选择副屏公布的另一 mode（若有）。 | 记录两屏各自的模式和连续画面。只有一种副屏 mode 时记录该事实，仍验证独立翻页。 |

E3 分两轮做。先单独观察物理热插拔产生的拓扑变化、Xorg/Xvfb 反应与 lease 状态，再观察插件按策略显式撤销时的行为。把 DRM 回包、内核热插拔事件和协议通知分别记时，避免把拔线等同于 lease 已被内核撤销。

### 分路线要点

| 路线 | 最容易被漏检的时刻 | 验证手段 |
| --- | --- | --- |
| A | lease 被强撤后 Xorg 仍存活，但 Present 队列和原应用不再前进。原控制助手死亡时 Xorg 可能仍持 fd。 | 记录旧 lease 操作和 Xorg 日志。取得全新 lease 后实测是否存在可用的重新接入机制。分别验证运行中接回与显式重启 Xorg 的代价，不能仅用重新运行启动命令作为会话恢复证据。 |
| B | 负责 KMS 的桥在等待失效的 flip。同时长期运行的 Xvfb 和应用原本可继续工作。 | 新授权后只重建桥、设备对象、BO 和抓图注册。让旧 X11 哨兵保持连接，比较重建后的实际画面。在退出时记录是否仍有未归还的抓图或显示槽。 |
| C | Kodi 的旧槽仍在扫描或能被甲写入，乙已经开始画。 | 新授权使用独立池。晚到的旧 `FRAME_READY` 和旧映射写入分别注入。乙的画面、序号与归还记录应独立，Xvfb 和哨兵继续运行。 |

## 结果分级与判定

| 级别 | 完成条件 | 选路用途 |
| --- | --- | --- |
| R0 | 原 X Server 和原 X 应用连接/窗口保持。重新取得授权并恢复首个可见新帧。 | 普通协调优先采用。 |
| R1 | 自动重建呈现桥或显示资源，原 X Server 和原连接/窗口仍保持，之后持续出帧。 | 记录中断时长和触发方式，可用于产品。 |
| R2 | 必须重建源 X Server 或应用连接/窗口才恢复可见输出。 | 普通协调先比较后续路线。若准备接受会话损失，由使用者明确选择。 |
| R3 | 在约定期限和已定义恢复动作后仍无进度，或正常改派需要人干预/重启 Kodi、容器或宿主。 | 存档卡点、错误和最后可用状态。继续考察后备路线。 |

刻意结束 X Server 的 E5、刻意重启 Kodi 的 E6 按各自注入点解释，勿把预期重建误判为普通切换的 R3。所有结论分别记“同一 X 连接是否保持”和“物理显示是否恢复”。首次移交、重新启动后可亮屏、某一次退出码为零，均不足以替代甲 → 乙 → 甲的端到端记录。

## 证据表

每行对应一个事件和一次运行。缺少执行条件写明具体原因。把表及原始日志存到本 change 的 `ref/verification/<运行编号>/`，保留实际命令与超时值。

| 后端/事件 | 初始/接替客户端、屏幕、代次 | 各相关 PID 与原连接/窗口标记 | 动作时间、末次成功事件/错误 | 旧占用/旧池状态 | 返回首帧耗时、实际画面 | 恢复等级、下一步 |
| --- | --- | --- | --- | --- | --- | --- |
| 未测 | 等待家中实验 | 未采集 | 未采集 | 未采集 | 未采集 | 未定级 |
