# 交接文档：音频歌词、封面与近期修复

## 1. 当前状态概览

- 工程：ESPlay Micro 掌机 LVGL 启动器（ESP-IDF v5.5.4 + LVGL 9.4）。
- 最近已提交节点：`5ce1644 feat: 支持 JPG/PNG/GIF 图片预览并改进 BUSY 状态灯`。
- 当前工作区还有未提交改动，主要分为两部分：
  1. **本次音频歌词/封面相关改动**（见第 4、5 节）；
  2. **此前遗留的电源/界面相关改动**（`power.c`、`hal_power.h`、`hal_power_esp.c`、`hal_power_stub.c`、`ui_chrome.c`、`ui_settings.c`），不是本次封面功能的直接实现，提交前请确认归属。
- 固件构建产物：`launcher/build/launcher.bin`，最近构建大小约 `0x12bda0`（约 1.17 MiB，远小于 launcher 的 2 MiB 分区）。
- 真机串口：此前 `COM6` 可用并完成过音频/BMP 修复验证；最后一次封面功能测试时 `COM6` 曾不可用，**封面/流式 PNG 新代码尚未在真机复测**。

## 2. 已完成并提交的历史修复（c55716d）

这些改动已在 `c55716d` 中提交并通过真机验证：

- **音乐无声**：`i2s_channel_write()` 超时参数被 `pdMS_TO_TICKS()` 二次换算，实际只剩约 10 ms，导致启动 DMA 时报 `ESP_ERR_TIMEOUT`。改为直接传毫秒。
- **BMP 1:1 放大失败**：画布分块原先分配在内部 RAM，碎片化后分配失败。改为优先 PSRAM 画布绘制缓冲，并保留回退。
- 其他性能重构（PSRAM、常驻音频任务、文本预览、文件管理器、主题样式等）见 `docs/OPTIMIZATION_PLAN.md`。

## 3. 歌词同步与多行滚动（已实现，真机可复测）

涉及文件：

- `launcher/main/preview/preview_audio/preview_audio_lrc.c/.h`
- `launcher/main/preview/preview_audio/preview_audio_ui.c/.h`
- `launcher/main/preview/preview_audio/preview_audio.c`

### 3.1 歌词时间同步

- 歌词刷新不再受 250 ms 的 UI 节流限制：`preview_audio_update_ui()` 中每次 20 ms 轮询都独立更新当前歌词行。
- 进度条、时间、编码信息等仍保持 250 ms 节流。
- 修复了旧逻辑中“行切换落在节流窗口里会被丢弃”的问题。

### 3.2 多行歌词窗口

- 布局为：**上方 1 行 + 当前行（最多 2 行）+ 下方 1 行**。
- 当前行根据文本宽度自动判断 1 行或 2 行高度；超过 2 行时在第二行末尾用 `LV_LABEL_LONG_MODE_DOTS` 省略。
- 非当前行固定单行高度并省略。
- 歌词视窗高度固定 `85 px`（5 个 17 px 行槽），已核算卡片高度，内容严格裁剪在视窗内。
- 采用 4 个复用 label 池，切换当前行时带 160 ms 缓动滚动动画；切歌/seek/多行跳转直接重置定位。
- LRC 解析按时间戳分组；同时间戳双语行合并显示为 `中文 / English` 单行；无时间戳歌词按行静态展示、不高亮。

### 3.3 LRC API 变化

旧 `preview_audio_lrc_get_text(pos, force)` 已替换为：

- `preview_audio_lrc_group_count()`
- `preview_audio_lrc_current_group(pos)`
- `preview_audio_lrc_group_text(group)`

调用顺序：`preview_audio_update_ui()` 取当前位置 → 当前 group → `audio_ui_update_lyrics()`。

## 4. 音乐封面（当前未提交，重点交接）

涉及文件：

- `esplay-sdk/hal-drivers/id3.c/.h`
- `launcher/main/preview/preview_audio/preview_audio.c`
- `launcher/main/preview/preview_audio/preview_audio_ui.c/.h`
- `launcher/main/preview/preview_image_decode.c/.h`
- `launcher/main/preview/preview_jpeg_progressive.c/.h`

### 4.1 封面来源优先级

1. **MP3 内嵌 ID3 APIC 封面**（JPEG / PNG）；
2. 音频同目录外部图片：
   - 同名：`歌曲名.jpg` / `.jpeg` / `.png`
   - 通用：`cover.jpg` / `cover.png` / `folder.jpg` / `folder.png` / `album.jpg` / `album.png` / `front.jpg` / `front.png`

外部封面复用原有文件路径解码器；内嵌封面使用新增的内存解码接口。

### 4.2 ID3 APIC 解析

`esplay-sdk/hal-drivers/id3.c` 新增：

- 支持 ID3v2.3/2.4 `APIC` 帧；
- 优先图片类型 3（Front Cover），否则取第一个可用图片；
- 通过文件签名嗅探真实格式，兼容 MIME 标注错误（例如 `image/jpeg` 实际是 PNG）；
- APIC 图片数据上限提高到 **3 MiB**；
- ESP 平台优先通过 `heap_caps_malloc(MALLOC_CAP_SPIRAM...)` 分配；
- `mp3_tags_t` 新增 `picture` / `picture_size` / `picture_type` / `picture_id3_type`；
- 调用者必须调用 `mp3_tags_release(tags)` 后再释放 `tags`（`preview_audio.c` 已处理）。

限制：

- 仅处理 APIC（ID3v2.3/2.4），未实现 ID3v2.2 `PIC`；
- 单帧超过 3 MiB 的 APIC 会被跳过；
- `mp3_read_tags()` 内部仍会 `memset(out, 0)`，复用同一个 `mp3_tags_t` 前须先释放旧图片。

### 4.3 封面显示与生命周期

- 右上角固定 `56×56` 封面框，位于播放器卡片头部右上方；
- 封面解码上限 `54×54`，居中显示；
- 无封面显示 `LV_SYMBOL_AUDIO` 占位图标；
- `preview_audio.c` 持有 `static image_document_t s_cover`：
  - 切歌时先解码新封面，再更新 UI，最后释放旧图；
  - 后台播放时保留封面，恢复前台重建 UI 后重新挂载；
  - 停止会话/关闭页面时释放像素缓冲。
- UI 内嵌 `lv_image_dsc_t cover_dsc`，生命周期与 `audio_ui_t` 绑定；必须保证 `s_cover.pixels` 比 UI 中 image 源更晚释放。

### 4.4 解码器扩展

`preview_image_decode.h` 新增：

- `image_png_make_single_idat(uint8_t *data, size_t size, size_t *out_size)`
- `image_document_open_mem(const uint8_t *data, size_t size, image_kind_t kind, int32_t max_w, int32_t max_h, image_document_t *doc)`

`preview_image_decode.c` 支持：

- 内存 JPEG（TJPGD）解码；
- 内存 PNG（lodepng）解码；
- 大 PNG 流式缩略图解码：
  - 先原地合并多个 IDAT 块为单个 IDAT（重算 IDAT CRC）；
  - 逐行解压、PNG 反滤波、直接降采样到目标尺寸；
  - ESP32 使用 `esp_rom`/miniz 的 `tinfl_decompress_mem_to_callback`；
  - 模拟器分支使用 lodepng zlib 解压；
  - 支持非隔行、8 bit、颜色类型 0/2/4/6（灰度/RGB/灰度+Alpha/RGBA）；
  - 调色板 PNG、隔行 PNG 不支持流式路径，会走小图完整 lodepng 路径或失败。
- `preview_jpeg_progressive.c` 扩展：
  - 支持从内存 JPEG 解码；
  - 支持 `JDR_FMT3` 基线 SOF0 的非标准采样布局回退（仅 DC 低频预览，用于封面足够）；
  - 原有渐进式 JPEG SOF2 DC 预览路径保留。

### 4.5 已遇到的两个具体文件原因

- `test_sd/132. MyGO!!!!! - 叶有灯.mp3`
  - APIC 是 1280×1280 基线 JPEG，但三个分量采样都是 `0x12`，被 TJPGD 拒绝（`JDR_FMT3`）。
  - 现在走内存 JPEG 低频回退，输出 `1280x1280 -> 54x54`。
- `test_sd/135. 蘑菇 - 文学者の恋文.mp3`
  - APIC 是 2.49 MB 的 1280×1280 RGBA PNG，超过旧 512 KB 上限，且完整 RGBA 解码需约 6.5 MB。
  - 现在先合并 IDAT，再流式逐行解压/降采样，输出 `1280x1280 -> 54x54`。

## 5. 验证记录

### 已通过

- 固件构建：`idf.py -C launcher build` 通过，无编译错误。
- 模拟器构建：`cmake --build launcher/sim/build --config Release` 通过。
- 模拟器回归：`python docs/verify_sim.py` PASS。
- 封面合成/实际文件模拟器验证：
  - 内嵌 JPEG、PNG APIC 成功；
  - 外部 `cover.png` 成功；
  - `09. MyGO!!!!! - 春日影 (MyGO!!!!! ver.).mp3`：小 APIC JPEG 成功；
  - `132. MyGO!!!!! - 叶有灯.mp3`：`embedded jpeg fallback 1280x1280 -> 54x54`；
  - `135. 蘑菇 - 文学者の恋文.mp3`：`embedded png streamed 1280x1280 -> 54x54`。

### 待真机确认

封面/流式 PNG/低频 JPEG 回退仅在模拟器验证过；真机需重点确认：

1. 135 大 PNG 的 PSRAM 分配与 `tinfl` 流式解码是否成功（关注 `preview_image` 日志）；
2. 132 非标准采样 JPEG 的低分辨率封面清晰度是否可接受；
3. 切歌/后台恢复时封面是否正常替换且无内存泄漏；
4. 连续快速切歌时 PSRAM 峰值是否稳定。

真机命令：

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware
. .\activate-idf.ps1
idf.py -C launcher -p COM6 build app-flash monitor
# 或
python docs/verify_device.py --port COM6 --flash --cycles 1 --hold-ms 1500
```

## 6. 已知限制与后续可选项

- 外部大 PNG（文件路径解码）仍受 `IMAGE_PNG_MAX_SOURCE_PIXELS = 500000` 限制；当前流式大 PNG 只用于内存 APIC。如果需要支持文件夹里 1280×1280 的 PNG 封面，可把路径解码也接到流式路径。
- 低频 JPEG 回退（progressive 或非标准采样）是 1/8 分辨率 DC 预览，54×54 封面通常可接受，但不如完整解码细腻。
- `MP3_PICTURE_MAX_BYTES` 为 3 MiB，覆盖大多数常见 APIC，但超大封面会被跳过。
- 歌词窗口当前最多 2 行当前歌词，超过仍省略；未实现全屏歌词或横向滚动（此前讨论过的方案 2/3 未采用）。
- 当前工作区未提交，提交前请确认是否一并提交电源/`ui_chrome`/`ui_settings` 等非本次改动。

## 7. 关键文件索引

| 文件 | 作用 |
|---|---|
| `esplay-sdk/hal-drivers/id3.c/.h` | ID3 文本/歌词/APIC 解析、`mp3_tags_release` |
| `launcher/main/preview/preview_audio/preview_audio.c` | 封面获取/生命周期、歌词更新调度、播放控制 |
| `launcher/main/preview/preview_audio/preview_audio_lrc.c/.h` | LRC 分组、当前行查询、合并文本 |
| `launcher/main/preview/preview_audio/preview_audio_ui.c/.h` | 播放器 UI、右上角封面、4 行歌词滚动与动画 |
| `launcher/main/preview/preview_image_decode.c/.h` | JPG/PNG/GIF 解码、内存解码、大 PNG 流式缩略图、IDAT 合并 |
| `launcher/main/preview/preview_jpeg_progressive.c/.h` | 渐进式 JPEG 与非常规基线 JPEG 低频回退 |
| `launcher/main/preview/preview_bmp.c` | 图片预览（含 BMP/JPG/PNG/GIF 显示与缩放） |
| `docs/OPTIMIZATION_PLAN.md` | 性能重构记录 |
| `docs/verify_device.py` / `docs/verify_sim.py` | 真机启动/模拟器 UI 自动化验证 |
