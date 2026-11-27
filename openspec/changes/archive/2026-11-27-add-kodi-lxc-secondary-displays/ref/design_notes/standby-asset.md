# 待机画面素材（PM5544 4K 位图）

## 来源与授权

- 矢量源：Wikimedia Commons `File:Philips_PM5544.svg`（公有领域测试卡图形），已存入
  [pm5544.svg](pm5544.svg)；缩略预览见 [pm5544.png](pm5544.png)。

## 生成流程（本地渲染，不依赖外部图床）

1. 用 Chromium headless 把 SVG 铺满 4K 画布渲染：

   ```html
   <img src="pm5544.svg" style="position:fixed;left:0;top:0;width:100vw;height:100vh;object-fit:fill">
   ```

   ```bash
   chromium --headless=new --no-sandbox --disable-gpu --hide-scrollbars \
     --window-size=3840,2880 --screenshot=pm5544_4k.png file://.../pm4k.html
   ```

2. 转成裸 RGB 并 gzip（level 9），得到发布用素材：

   ```python
   Image.open("pm5544_4k.png").convert("RGB").tobytes() -> gzip
   ```

产物：

| 文件 | 说明 |
| --- | --- |
| `panel/assets/pm5544_4k.png` | 4K 渲染源图（3840×2880） |
| `panel/assets/pm5544_4k.rgb.gz` | 发布素材：裸 RGB gzip，约 565 KB |

## 运行时

- 垫片启动后首次需要画待机时，用 **zlib**（Kodi 已链接 `libz.so.1`）解压到内存；
- 采用 **scale-to-fit**：`s = min(面板宽/3840, 面板高/2880)`，居中放置，放不下的部分留黑边；
- 采样为最近邻（测试卡边缘清晰，缩放后不糊）；
- 素材安装路径 `/usr/share/koxide/pm5544_4k.rgb.gz`（回退 `/opt/panel/pm5544_4k.rgb.gz`）；
- 解压失败或文件缺失时，回退到垫片内置的程序化彩条/圆环绘制。

## 依赖说明

只用到 **libz** 与 **libm**，两者都是 Kodi 进程里已经加载/系统必备的库，没有引入新的运行时依赖。
