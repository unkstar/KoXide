# KoXide 副屏后端与切换

## Purpose

定义三种受支持的副屏呈现后端，以及它们对缓冲、帧生命周期和显示服务器的共同约束。

## ADDED Requirements

### Requirement: 三种后端必须都能上屏

实现 MUST 至少支持三种模式，由 `/etc/panel-backend` 选择，共用同一块副屏与同一份配置。

#### Scenario: xvfb+pipe

- **WHEN** 选择 `xvfb+pipe`
- **THEN** Xvfb 常驻，采集进程把画面写入共享 FIFO，Kodi 侧垫片读帧后翻页
- **AND** 该模式必须保留为回退路径

#### Scenario: xvfb+dma

- **WHEN** 选择 `xvfb+dma`
- **THEN** Xvfb 常驻，客户端呈现进程持有 lease，把画面写入扫描缓冲并直接 `SetCrtc`/`PageFlip`

#### Scenario: wayland

- **WHEN** 选择 `wayland`
- **THEN** sway（wlroots）以 headless 后端常驻，Chromium 作为 Wayland 客户端渲染
- **AND** 呈现进程用 `zwlr_export_dmabuf` 取得合成器输出的 dma-buf，导入后直接翻页（零拷贝）

### Requirement: 扫描缓冲必须是线性的

实现 MUST 只提交 i915 可扫描输出的缓冲；合成器的 tiled/compressed 缓冲 MUST NOT 直接用作扫描缓冲。

#### Scenario: 合成器默认分配 tiled

- **WHEN** Wayland 合成器以默认 modifier 分配输出缓冲
- **THEN** `AddFB2WithModifiers` 返回 `EINVAL`
- **AND** 启动合成器时必须强制线性分配（如 `WLR_EGL_NO_MODIFIERS=1`）

#### Scenario: 需要 CPU 写入的缓冲

- **WHEN** 呈现路径需要 CPU 写入扫描缓冲
- **THEN** 使用 lease fd 上的 dumb buffer 或 `/dev/dma_heap/system` 分配的 dma-buf
- **AND** 记录 `udmabuf` 需要 sealed memfd 与 `CAP_SYS_RAWIO` 的限制

### Requirement: 帧生命周期必须跟随翻页完成

呈现进程 MUST 使用帧池，并且只在该槽已不再被扫描输出时回收。

#### Scenario: 立即销毁已提交的帧

- **WHEN** 呈现进程在提交后立刻释放该帧的 dma-buf
- **THEN** 后续 `PageFlip` 返回 `ENOENT`
- **AND** 必须改为保留最近 2–3 帧，翻页成功后才回收旧槽
