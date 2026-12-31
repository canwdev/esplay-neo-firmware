# 音乐播放器交接文档

## 1. 当前状态概览

- 工程：ESPlay Micro 掌机 LVGL 启动器（ESP-IDF v5.5.4 + LVGL 9.4）。
- 播放器已完成界面重做、异步封面/元数据解析、元数据解析开关以及像素字体统一。
- 最新固件构建产物：`launcher/build/launcher.bin`，大小约 `0x12caa0`（约 1.17 MiB）。
- 最近一次界面/歌词调整尚未按用户要求烧录真机。

## 2. 播放器界面布局（320×240）

播放器采用“封面优先”的双栏极简布局：

- **顶部 chrome**：左侧音乐图标、居中播放状态文字（`Playing` / `Paused` / `Stopped`）、右侧电池图标；标题不再显示文件名。
- **封面区**：左上角 `160×160` 圆角封面（`AUDIO_UI_COVER_BOX_SIZE` / `AUDIO_UI_COVER_MAX_DIM`）。
  - 有封面时显示封面。
  - 无封面或解码失败时**隐藏封面框**，不显示占位图标；右侧信息列扩展到全宽并左对齐。
- **右侧信息列**：
  - 歌曲标题（单行省略）
  - 歌手/专辑（单行省略）
  - 技术信息（格式/采样率/码率/声道，横向滚动）
  - 1px 分隔线
  - 歌词窗口：`85px`（5 个 17px 行槽）。当前句 1~3 行时显示“上一句 + 当前句 + 下一句”；当前句 4~5 行时自动扩展为全宽 5 行高度，并隐藏前后句；超过 5 行才省略；切换行保留 160ms 缓动动画。
- **进度行**：当前时间 + 4px 细进度条 + 总时长。
- **底部信息行**：仅图标状态（▶/⏸/⏹）、曲目序号、播放模式、EQ 预设、音量图标+百分比；无胶囊背景色。
- 底部文字、时间、模式、EQ 均统一使用点阵字体 `ui_font_esplayfont`。
- 图标仍使用 Montserrat 14 的 `LV_SYMBOL_*` 字形，通过 `ui_font.c` 中的包装字体修正基线：
  - 像素字体 fallback 图标向下修正 2px；
  - 显式 `ui_font_builtin()` 图标向下修正 1px。

## 3. 异步播放与元数据/封面解析

涉及文件：

- `launcher/main/preview/preview_audio/preview_audio.c`
- `launcher/hal/platform_thread.h`
- `launcher/port/esp32/platform_thread_esp.c`
- `launcher/port/sim/platform_thread_sim.c`

### 3.1 播放优先

`preview_audio_start_track()` 现在按以下顺序执行：

1. 立即调用 `audio_play_file_async(path)` 启动音频；
2. 清理旧封面/歌词/标签并更新界面为文件名占位；
3. 若元数据解析开启，向后台 worker 提交当前路径和代号（generation）；
4. 后台 worker 先等待约 60ms，让音频任务完成打开文件和起播，再解析 ID3 与解码封面；
5. UI 定时器轮询结果并应用到标签、歌词和封面。

快速切歌时代号递增，旧任务结果会被丢弃；worker 每次请求只处理最新代号，避免旧封面长时间阻塞新请求。

### 3.2 后台 worker 实现

- ESP32：FreeRTOS 独立任务（16KB 栈，优先级 1，低于音频任务优先级 5）。
- 模拟器：SDL 线程（`SDL_CreateThread`，detach）。
- 互斥：ESP32 使用 FreeRTOS mutex，模拟器使用 `SDL_mutex`。
- worker 结果包含：标签缓存（标题/歌手）、歌词原文、`image_document_t` 封面像素。
- 封面像素和结果结构优先从 PSRAM 分配。
- 大 APIC 读取在 `id3.c` 中按 8KB 分块，并在块间 `taskYIELD()`，避免长时间占用 SD/FatFS 锁影响音频读取。

### 3.3 真熄屏延迟加载

- 当背光处于真熄屏（`ui_backlight_is_off()`）时，切歌/自动下一首只播放音频并使用文件名 fallback，不提交元数据解析请求；worker 在解析前也会检查熄屏状态并退回待处理，不读取 ID3/APIC 或解码封面。
- 进入真熄屏时会取消尚未完成的元数据请求并清空待应用结果；已经加载完成的标签/封面保留，不重复解析。
- 亮屏后由 `preview_audio_session_tick()` 检测并仅为当前曲目补发一次元数据请求；快速切歌仍通过 generation 丢弃旧结果。
- 半熄屏（插电半亮/预熄屏）不视为真熄屏，仍可正常加载元数据。
- 回归：`python docs/verify_power.py` 在模拟器中验证“熄屏自动切歌 deferred → 亮屏后 request”。

### 3.4 元数据解析开关

- 新增设置项 `SettingMusicMetadata`（NVS 键 `music_meta`，默认开启）。
- 设置页行标题：**Music Metadata**，值显示 `Music Metadata: On` / `Music Metadata: Off`。
- 关闭后彻底不解析音乐元数据：
  - 不调用 `mp3_read_tags()`；
  - 不读取内嵌 APIC；
  - 不扫描同目录外部封面；
  - 不解析歌词（`preview_audio_lrc_parse(NULL)`）；
  - 标题显示文件名、作者为空、封面隐藏；
  - 技术信息仍由音频解码器实时提供，但不附加 `LRC` 标记。
- 播放中切换开关会立即清理或重新请求当前歌曲的元数据。

### 3.5 Seek 噪音与歌词同步修复

- **左右键 Seek 机关枪噪音与长按进度更新**：
  - Seek 时保持功放与 I2S 通道运行；先将队列淡出并补入静音，期间每个按键重复都实时更新解码位置和 `s_position_ms`，进度条/时间/歌词跟随刷新；松手后在同一 I2S 通道淡入恢复。
  - 后续分析发现：帧头同步正确不代表 MP3 解码器状态完整。旧版快速 Seek 在任意目标帧上 `mp3dec_init()` 后立即输出，Layer III 的 bit reservoir / 合成滤波器尚未预热，I2S 重建无法修复已经损坏的 PCM。现在定位目标帧后回退最多 12 个连续帧，先静音解码并丢弃预卷帧，再从目标位置恢复可听输出；共享实现位于 `mp3_probe_preroll_start()`，真机与模拟器同步。
  - 长按期间不再累积到松手后才跳转，因此不会跳过量或直接切歌；长按重复速率独立于音量调节（350ms 首延迟、160ms 重复、最多 2 倍步进）。
  - I2S 开启 `auto_clear_after_cb = true`，DMA 欠载时输出静音而不是循环旧缓冲。
  - 暂停时 Seek 完成后保持功放关闭。
- **Seek 后歌词对不上**：
  - 新增 `esplay-sdk/hal-drivers/mp3_probe.h`：解析 ID3v2/ID3v1 边界，跳过 Info/Xing 头帧，解析 Xing/Info（帧数、字节数、TOC）与 VBRI。
  - MP3 时长基于真实帧数计算，不再把封面/ID3 标签字节算入音频时长。
  - CBR（Info）使用音频媒体区线性字节偏移；VBR（Xing TOC）使用 TOC 插值；Seek 后再验证 Layer III 帧头与下一帧，避免假同步。
  - 模拟器 `audio_sim.c` 同步相同逻辑，保持跨平台行为一致。
  - 真机与模拟器会在 seek 时输出 `seek target=...ms probe=... vbr=... toc=...` 日志便于核对。
  - 目标位置最多限制在 `duration - 1000ms`，并从目标前 2KB 开始扫描帧头，避免目标接近末尾时找不到帧而掉入全文件解码；快速 Seek 失败时也不在长文件上执行全量从头解码，防止高优先级音频任务长时间占用导致 UI 卡死。
- **切歌/停止时的轻微“嗒”声**：
  - MP3 播放仍从第一个 MPEG 帧（含 Info/Xing 头帧）开始解码以保持码流/位池状态完整；Seek 定位仍使用跳过 Info 帧后的媒体起点。
  - 每次输出链路启动/Seek 恢复后对首 10ms PCM 做淡入；Seek 不再关闭 AMP 或拆 I2S，而是将当前 DMA 音频淡出、补入静音，完成后在同一输出链路淡入恢复，避免功放电源切换产生点击声。
  - 曲目结束或被切歌中止时，在 DMA 队列尾部追加 10ms 淡出和一整环静音。检测到下一首时保留 AMP/I2S 供电并复用输出；没有下一首时才关闭功放和 I2S。实际 I2S 时钟采样率单独记录，不能与新曲解码采样率共用状态，以免切歌时沿用旧时钟导致变速。
  - 模拟器同步从头帧开始解码；实体 AMP/切歌瞬态仍需真机确认。
- 验证：
  - 23~320 秒真实 MP3（含 131KB/191KB/2.5MB ID3 标签）模拟器测试：`probe=1`，CBR Info 与 VBR Xing 均正确识别。
  - 2 秒长按测试产生 11 次连续进度更新（约 160ms/次）且只启动 1 首曲目、无切歌；松手后恢复播放。
  - WAV seek 同步验证通过。

## 4. 封面解码与真机修复

与首版相比的修复：

- **PSRAM 内存检查**：新增 `platform_free_heap_all()`，使用 `heap_caps_get_free_size(MALLOC_CAP_8BIT)`，把 PSRAM 计入可用内存；避免大 PNG 封面在真机被误判内存不足。
- **大 PNG 流式解压**：改用低层 `tinfl_decompress()`，`tinfl_decompressor` 和 32KB 字典放入 PSRAM，避免 `tinfl_decompress_mem_to_callback()` 在 8KB 主任务栈上分配大状态导致栈溢出或内部 RAM 分配失败。
- **图像解码互斥**：`image_decode_init()` 创建解码互斥锁并预初始化 LVGL draw buffer handlers；`image_document_open()` / `image_document_open_mem()` 串行执行，避免后台封面解码与前台图片预览同时解码。
- 渐进式 JPEG/非标准采样 JPEG 的回退路径同步使用 `platform_free_heap_all()` 检查内存。
- 封面解码尺寸：`AUDIO_UI_COVER_MAX_DIM = 160`（RGB565 约 51KB PSRAM）。

## 5. 歌词窗口

- 布局常量：
  - `AUDIO_UI_LYRIC_ROWS = 5`
  - `AUDIO_UI_LYRIC_ROW_H = 17`
  - `AUDIO_UI_LYRIC_VIEW_H = 85`
  - `AUDIO_UI_LYRIC_POOL = 4`
- 同步模式下：
  - 当前句为 1~3 行：上一句 1 行 + 当前句 + 下一句 1 行（3 行当前句正好占满 85px）。
  - 当前句为 4~5 行：自动切换为仅显示当前句，使用完整 85px 视窗（4 行居中、5 行占满），不显示前后句。
- 当前句高度由 `audio_lyric_measure_h()` 按实际换行行数计算，最多 5 行；超过 5 行才使用省略号。
- 4 个 label 复用池 + 160ms 缓动滚动动画保留。

## 6. 设置页变更

- 设置项顺序：Back / Brightness / Volume / **Music Metadata** / Theme / Screen Off / Reboot / Screen Test。
- 左右键切换 `Music Metadata` 开关；A 键也可切换。
- `docs/verify_sim.py` 的按键脚本已同步新增一行导航并覆盖开关切换。

## 7. 验证记录

### 已通过

- 模拟器构建通过。
- `python docs/verify_sim.py`：PASS。
- `python docs/verify_power.py`：PASS（真熄屏延迟加载元数据、未插电满电标志不误唤醒、插电保持半熄屏）。
- 模拟器验证大 PNG 封面歌曲：音频先起播，后台成功输出 `embedded png streamed 1280x1280 -> 160x160`。
- 模拟器验证关闭 `Music Metadata` 后打开同一歌曲：音频正常启动，且不触发封面解码日志。
- ESP32 固件构建通过（最新 C 代码已编译，按要求未烧录）。

### 待真机确认

1. 大 PNG 封面歌曲在真机后台解码期间音频是否连续无卡顿；
2. 快速连续切歌时后台线程结果丢弃、PSRAM 峰值是否稳定；
3. 3~5 行当前歌词在 320×240 上的显示与动画效果；
4. 元数据开关在真机 NVS 持久化及播放中切换行为；本次 MP3 seek 解码预卷修复也需真机确认恢复播放时噪音已消失。

## 8. 关键文件索引

| 文件 | 作用 |
|---|---|
| `esplay-sdk/hal-drivers/id3.c` | ID3 标签 / APIC 解析；APIC 分块读取并让出 CPU |
| `esplay-sdk/hal-drivers/include/settings_types.h` | `SettingMusicMetadata` 枚举 |
| `esplay-sdk/hal-drivers/settings.c` | NVS 设置键（`music_meta`） |
| `launcher/main/preview/preview_audio/preview_audio.c` | 播放流程、异步元数据 worker、元数据开关、封面生命周期 |
| `launcher/main/preview/preview_audio/preview_audio_ui.c/.h` | 播放器布局、歌词窗口（当前句最多 5 行，4~5 行隐藏前后句）、封面显示 |
| `launcher/main/preview/preview_image_decode.c/.h` | 图片解码、流式大 PNG、PSRAM 内存检查、解码互斥 |
| `launcher/main/preview/preview_jpeg_progressive.c` | 渐进式/非常规 JPEG 低频解码与内存检查 |
| `launcher/main/ui_font.c` | 像素字体与 Montserrat 图标基线修正包装 |
| `launcher/main/ui_settings.c/.h` | 设置界面及 `Music Metadata` 开关读写 |
| `launcher/hal/platform_thread.h` | 跨平台线程/互斥抽象 |
| `launcher/port/esp32/platform_thread_esp.c` | ESP32 FreeRTOS 任务与互斥实现 |
| `launcher/port/sim/platform_thread_sim.c` | 模拟器 SDL 线程与互斥实现 |
| `launcher/port/esp32/platform_mem_esp.c` | 堆统计（DRAM / DRAM+PSRAM） |
| `docs/verify_sim.py` | 模拟器 UI 自动化回归脚本 |
| `docs/screenshot_sim.py` | 模拟器自动截图 / 合成截图脚本（支持 `--track`、`--out`、`--compose`、`--region`、`--scale`） |
| `docs/screenshots.png` | 功能截图总览（含最新音乐播放器界面） |
