# KoXide 显示路径、时序与恢复设计

## Context

Kodi 持有物理显示设备的原始 DRM master。配置中的主屏留给 Kodi。每个可出租副屏对应一个 connector、可用 CRTC 和该显示路径需要的 plane。家中已有副屏输出，先核对它实际调用的 `drmModeCreateLease()`、BO 分配、建 FB 与翻页入口。若现有代码仅在 Kodi 的 master 上驱动第二个 CRTC，实验时需显式创建 lease。

DRM lease fd 代表对一组 KMS 资源的控制权。DMA-BUF fd 引用像素存储。二者均可经同宿主机的路径型 Unix socket 用 `SCM_RIGHTS` 传给接收进程。传递的是内核对象的引用，接收端使用自己收到的 fd 编号。角色、格式、尺寸、每个内存 plane 的 fd 索引、offset、stride 和 modifier 由协议说明。[Linux DRM lease](https://docs.kernel.org/gpu/drm-uapi.html#drm-display-resource-leasing) · [Unix socket](https://man7.org/linux/man-pages/man7/unix.7.html) · [像素缓冲交换](https://docs.kernel.org/userspace-api/dma-buf-alloc-exchange.html)

## Goals / Non-Goals

优先让副屏的实际输出进程控制该屏支持的 mode 和翻页节奏，维持可切换的 X11 工作现场，并允许 Kodi 决定屏幕归属。此次用一台 PVE、一个受保护主屏和至少一个副屏检验设计。输入设备转发、跨宿主视频传输和替换虚拟化驱动属于独立项目。

## Decisions

### 1. 分开验证授权、像素访问和显示时序

路径型 socket 放在两个 LXC 共同挂载的专用宿主目录。按现有 UID/GID 映射设置目录和 socket 权限。抽象 socket 名称受 network namespace 隔离。设备策略、AppArmor、seccomp 和接收端驱动能力都可能影响具体操作。若接收失败，先用普通 `memfd` 定位通道问题，再分别检查 lease 枚举/提交、DMA-BUF 的 CPU 映射或 GPU 导入。这些是不同的实验结果。[Linux 网络 namespace](https://man7.org/linux/man-pages/man7/network_namespaces.7.html) · [Linux fd 接收检查](https://docs.kernel.org/core-api/kernel-api.html#c.security_file_receive)

| 优先级 | 跨 LXC 交付 | 分配/注册扫描输出缓冲 | 谁提交副屏 KMS | 源应用连接 |
| --- | --- | --- | --- | --- |
| A · 客户端 Xorg | lease fd | 客户端 Xorg 的 KMS 后端 | 客户端 Xorg | 实际驱动副屏的 Xorg |
| B · 客户端接入 Xvfb | lease fd | 客户端呈现进程在 lease 所指向的物理 DRM 设备上分配 BO 并注册 FB | 客户端呈现进程 | 原有 Xvfb |
| C · Kodi 翻页 | Kodi 导出的 DMA-BUF fd 和布局 | Kodi 分配双缓冲或更多并注册 FB | Kodi 插件的副屏输出逻辑 | 原有 Xvfb |

一次授权只选一种后端，一组物理显示资源在同一时刻只有一个提交方。插件作为出租方，也要把已租副屏排除在 Kodi 日常 modeset、重扫及主屏播放刷新率切换的提交范围以外。租约保留或撤销都要以真实的 KMS 状态为准。

### 2. A 优先验证直接驱屏与再次获得屏幕

客户端启动器先经 socket 接收 lease，只让约定的 fd 在 exec 到 Xorg 时继续打开，再将**子进程中的编号**传给 `-masterfd <fd>`。选择 `modesetting` 驱动。Xorg 会使用传入的 DRM fd。上游在 setuid/setgid 运行方式下拒绝该参数。实验记录 Xorg 版本、实际选用的驱动、seat/VT 和日志。副屏连接器不可用时应检查租约对象以及驱动探测路径，保持 Kodi 的主 VT 和主屏可用。[Xorg 参数解析](https://github.com/mirror/xserver/blob/master/hw/xfree86/os-support/linux/lnx_init.c#L359-L369) · [modesetting 使用传入 fd](https://github.com/mirror/xserver/blob/master/hw/xfree86/drivers/modesetting/driver.c#L1052-L1075)

应用通过这个 Xorg 的 `DISPLAY` 连接，才能使用该屏 KMS/Present 时序。用 RandR 在副屏实际公布、资源组合也支持的 mode 中选择刷新率。固定 60 Hz 的输出可以让 30 fps 的帧各保留两次扫描。page flip 只决定某次刷新起显示哪个 FB。测试用 X 客户端提交可见且带帧序号的内容。[XRandR](https://www.x.org/archive/X11R7.5/doc/man/man1/xrandr.1.html) · [KMS 翻页](https://docs.kernel.org/gpu/drm-kms.html#crtc-functions-reference)

`-masterfd` 是启动入口。租约被撤销后，重新申请得到新的 lease fd。旧 fd 上的重复引用不能获得新授权。需实测正在运行的 Xorg 是否能停止排队、保留原客户端连接，并通过目标版本实际支持的方式重新输出。若只靠重启 Xorg 才能亮屏，要把旧窗口和连接的损失写入结论。Xorg 负责读取该 DRM 文件上的事件，观察程序用 Present 通知、Xorg 日志或显示器画面核验翻页，以免另一读取者消费它的事件。长期固定持有 lease 的独立显示服务是另一种部署选择，它自身正常运行不能替代客户端被改派后的 A 路线恢复实验。

### 3. B 把 Xvfb 会话与物理输出的存活分开

源 X 应用继续连接常驻 Xvfb。客户端呈现进程持有 lease，通过可用的 DRM dumb buffer 或 GBM 路径在本地创建可扫描的 BO，取得实际 pitch/format 并注册 FB。若 GPU 渲染另开 render node，应先确认它与 lease 所指设备的关系。本路线的 CPU 抓帧优先使用 lease 设备上的线性可写缓冲，不依赖解码 VF 能导入 PF 的 BO。

可先用本地 MIT-SHM 常规共享段抓取画面，再按源/目的 stride 写空闲 BO。随后用 `xcb_shm_attach_fd` 验证 Xvfb 能否接收这个 BO 的 DMA-BUF fd，将 `xcb_shm_get_image` 直接写入扫描缓冲。后者没有任意指定目标行距的参数，要求格式、行距、offset、容量及可写映射兼容。直接路径仍有 Xvfb 软件 framebuffer 的抓图写出。被撤销时优先只停止/重建呈现进程，原 Xvfb 和应用继续工作。[Xvfb](https://xorg.freedesktop.org/releases/X11R6.8.2/doc/Xvfb.1.html) · [MIT-SHM 接口](https://xcb.freedesktop.org/manual/group__XCB__Shm__API.html) · [X Server 抓图实现](https://github.com/mirror/xserver/blob/master/Xext/shm.c)

### 4. C 让像素跨容器，翻页留在 Kodi

Kodi 为本次授权分配可扫描、可导出、能由客户端 CPU 写入的一组 BO，创建 FB，传 DMA-BUF fd 与真实布局。客户端用已有 Xvfb 采集路径填入空闲槽，仅发送槽号和帧序号。Kodi 等帧写完，再提交到副屏，收到切入新 FB 的完成事件后归还**被替换的旧槽**。CPU 直接 `mmap` DMA-BUF 时用 `DMA_BUF_IOCTL_SYNC` 的 `START/END | WRITE` 包住实际 CPU 写入。异步抓图以 X11 回复确认写完。若改用 GPU 写，必须选用经过实测的隐式同步或传入有效的生产完成 fence。缓存同步、GPU 完成、显示释放分别处理。[DMA-BUF 同步](https://docs.kernel.org/driver-api/dma-buf.html) · [KMS 明确同步](https://docs.kernel.org/gpu/drm-kms.html#explicit-fencing-properties)

槽从空闲、写入、就绪、已提交到正在扫描，只有设备不再读取才可复用。授权代次可过滤迟到的通知。旧进程仍可能持有甚至继续写已经映射的 DMA-BUF。跨客户端改派时分配独立的新池，必要时先翻到 Kodi 私有的过渡 FB，使旧池退休。物理拔线导致 flip 事件缺失时，使用有界等待和实际 KMS 停用/重置的证据判断释放。设备状态不明时隔离旧池和输出，稍后重新探测。

### 5. 先选路，再冻结产品协议

第一轮只实现探针与测试所需的握手。两类 fd 均先测试并分别记结论。A、B 依赖跨 LXC 的 lease，B 在客户端本地使用的缓冲无需跨 LXC。C 依赖跨 LXC 的 DMA-BUF。高优先级路线无法显示或正常协调会话时，记录原因后再深化下一条。每条具备前置条件的路线仍需完成最小恢复探针。只有入选路线需要完整产品接入。若三条均无法满足可接受的恢复条件，保留 pipe，并把实测的会话损失和可行取舍交给使用者决定。

[控制协议](ref/design_notes/2026-11-20-control-protocol.md)给出配置、枚举与排他授权的 v1 草案。显示器的配置身份、拓扑版本和客户端授权代次彼此独立。Kodi 始终可以主动将副屏改派给另一个已获允许的客户端。

## Risks / Trade-offs

| 真机不确定项 | 用来决定是否采用的证据 |
| --- | --- |
| Xorg 首次显示成功，失去 lease 后却卡在 Present 或重启时丢失桌面 | A → B → A 切回后，原 X11 连接、窗口随机标记及连续帧是否仍可用 |
| 显示器热插拔导致 connector ID、可用模式或 EDID 变化 | 重枚举、稳定配置别名匹配、重新授权和新帧可见，主屏无瞬时误占 |
| 两端看到同名 `renderD*`，实际使用不同 PCI function | 记录宿主 BDF/physfn。分别给出 CPU mmap、GPU PRIME 导入及 KMS 实际输出结果 |
| Xvfb 帧布局与副屏 pitch 不同，写扫描缓冲的代价高 | 检查边缘色块、行尾标记，比较直接写与逐行拷贝的 CPU 占用、延迟和帧间隔 |
| 被撤销后旧 FB 仍在扫描，或控制通道断开而 Xorg 仍持有 fd | 验证旧授权失效、旧像素停止影响新画面、无悬挂等待和 fd 持续增长 |

复现条件、命令、阈值选择、原始输出和每轮恢复等级归入本 change 的 `ref/verification/<运行编号>/`。本目录由家中实验生成。
