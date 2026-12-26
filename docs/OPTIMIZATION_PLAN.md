# 性能优化与代码重构执行计划

目标设备：ESPlay Micro（ESP32-D0WD-V3，240 MHz，8 MB PSRAM，320×240 ILI9341 SPI 屏，I2S 音频，SD 卡）。
原则：改动最小化、跨平台（`TARGET_ESP32` / `TARGET_SIM` 均需编译通过）、每阶段构建验证、硬件相关项保留可回退设计。

优先级说明：**P0** = 低风险高收益 / 消除明显阻塞与磨损；**P1** = 热路径与内存优化；**P2** = 结构性重构；**P3** = 配置与硬件相关项（可安全回退）。

---

## P0 — 低风险快速收益

- [x] `esplay-sdk/hal-drivers/id3.c`
  - 删除逐帧调试 `printf`；复用解码缓冲，避免每帧 `malloc/free`；USLT 不再拷贝临时缓冲；解析失败帧改用 `fseek` 跳过（修复含 APIC 封面帧时后续标签丢失）；歌词上限与 LRC 对齐到 8 KB。
- [x] `preview/preview_audio/preview_audio.c`
  - WAV 跳过 ID3 解析；`mp3_tags_t` 从主任务栈移到堆上并复用；删除重复 `memset`；降低热路径日志级别；切歌/停止时 NVS 状态保存合并为一次提交（由 settings 防抖统一处理）。
- [x] `launcher/port/esp32/platform_log_esp.c`
  - 先按 `esp_log_level_get(tag)` 判断级别，过滤日志不再执行 `vsnprintf`。
- [x] `esplay-sdk/hal-drivers/settings.c` + `include/settings.h`
  - 值未变化时跳过 NVS 写入；`nvs_set_*` 后延迟合并提交（800 ms 防抖），退出/重启前 `settings_flush()`；新增 `settings_flush` / `hal_settings_flush`。
- [x] `launcher/main/ui_backlight.c`
  - 唤醒时不再读取 NVS，仅使用 RAM 缓存；设置页/音频调音量同步更新缓存；新增亮度缓存更新接口。
- [x] `launcher/main/ui_chrome.c`
  - 电池图标按档位缓存，档位未变化不刷新 label；去掉 `lv_snprintf` 字符串拷贝；不再依赖父节点反查全局指针。
- [x] `launcher/main/ui_settings.c`
  - 主题切换不重建整页：`ui_theme` 使用共享样式 + 报告样式变化；设置页行/信息块改用共享按钮样式并通过 `LV_STATE_FOCUSED` 自动着色。
- [x] `esplay-sdk/hal-drivers/power.c`
  - 检查 ADC/校准返回值；电量采样 4 次、周期 1 s，结果带 1 s 缓存供 UI 读取；共享标志加 `volatile`。
- [x] `esplay-sdk/hal-drivers/sdcard.c`
  - 修复 `sdcard_files_get` 错误路径泄漏、返回值约定；`qsort` 替代手写快排；修复 `strncpy` 未补 NUL；`max_files` 5 → 8。
- [x] `esplay-sdk/hal-drivers/lcd.c`
  - `max_transfer_sz` 对齐 LVGL 局部缓冲（约 15 KB）而非整帧 150 KB。
- [x] `esplay-sdk/hal-drivers/gamepad.c`
  - I2C 超时 50 ms → 10 ms，失败保持上次按键状态；任务退出等待改为轮询确认。
- [x] `launcher/main/launcher_main.c`
  - 主循环延迟上限放宽（20 ms/100 ms → 按 `lv_timer_handler` 返回值）；tick 5 ms → 10 ms；HAL 初始化统一走 `hal_*`。
- [x] `launcher/main/preview/preview_registry.c` / `preview_text.c`
  - 扩展名匹配将 `strrchr` 移出循环并去掉 `can_open` 中的 `stat` IO；注册表提供 `preview_app_for_path()` 避免重复探测与重复 `can_open`。
- [x] `launcher/main/preview/preview_emulator.c`
  - 合并扩展名匹配逻辑；去掉重启前固定 100 ms 延时；创建目录仅在必要时进行；清理未使用状态。
- [x] `launcher/main/file_manager.c`
  - 目录扫描单遍（动态扩容，小目录显著降低堆占用）；
  - 条目缓存大小/图标类型，焦点移动热路径不再 `stat`、不再 `preview_can_open`；
  - 行文本仅在窗口/条目变化时更新，焦点样式只更新旧/新两行；去掉重复 `apply_single_line`；
  - `fm_entry_t` 增加元数据缓存字段；递归删除限制深度。

## P1 — 热路径与内存优化

- [x] `preview/preview_bmp.c`
  - 去掉 `lv_draw_buf_clear` 与逐瓦片 `platform_sleep_ms(1)`；
  - 解码按 bpp 特化内联，消除函数指针逐像素调用；
  - 行缓存扩展为多行块读（约 8 KB / 块），减少 SD seek/fread 次数；
  - 平移/缩放仅在画布重建时提升标签层级；修复 `bmp_ensure_canvas` 双重释放。
- [x] `preview/preview_text.c`
  - 解码缓冲与 8 KB 窗口缓存复用（`text_doc_t` 持有），跨页索引不再每页重复读 SD；
  - 去掉 `raw_after` 逐字节映射表（峰值由 ~82 KB 降至 ~33 KB 以内）；通过二次轻量扫描求原始偏移；
  - `realloc` 扩容偏移表并按文件大小预估初始容量；
  - 状态栏节流 + 文本变化比较后再更新 label；翻页文本缓存（避免重复解码同一页）。
- [x] `preview/preview_audio/`
  - 音量 Q15 定点化，块级读取增益；WAV float 路径统一经过 EQ/音量；
  - EQ 跳过无系数频段，支持实际采样率（`eq_set_sample_rate`）；
  - MP3 读取改低水位批量补充，消除每帧 16 KB `memmove` 与小 `fread`；
  - seek 累计增量并合并重复请求；
  - UI 快照构造前先做息屏/节流判断，tech 文本与 LRC 文本缓存，`force` 只绕过节流不绕过去重；音量调节仅更新音量 label；
  - 播放列表接管共享名列表所有权（零拷贝），支持任意 stride，动态增长；随机顺序懒初始化，`shuffle_order` 用 `uint16_t`；
  - LRC 同一行复用已构建文本；歌词缓冲与 ID3 对齐。
- [x] `launcher/main/file_manager.c`
  - 打开预览时共享名列表直接复用目录条目数组（原地过滤 + 所有权移交），峰值堆由 ~130 KB 降至目录条目本身（小目录数 KB）。
- [x] `launcher/main/ui_home.c`
  - 缓存磁贴/布局坐标，焦点切换不再 `lv_obj_update_layout` 两次；复用动画（先删旧动画）；标题文本变化才写 label；磁贴描述表 + `user_data` 绑定。
- [x] `launcher/main/ui_screen_test.c`
  - 模式描述表化；纯色/渐变复用同一填充对象；Gamut 树只构建一次（显隐切换）；遮罩样式仅初始化一次。
- [x] `launcher/main/input_bridge.c`
  - 单一采样路径：20 ms 定时器采样并缓存，LVGL 读回调直接使用缓存，不再重复调用 HAL。

## P2 — 结构性重构

- [x] 音频播放器常驻单任务（`esplay-sdk/hal-drivers/audio.c`）
  - `audio_init()` 创建一次任务；播放/停止/切歌通过受保护的待播放路径 + 停止标志通信，不再每次创建/删除任务和信号量；消除 2 s UI 阻塞与新旧任务竞态；
  - 降低任务优先级（10 → 5），WAV 读缓冲移出栈，大缓冲优先分配 PSRAM（不可用时回退内部 RAM）。
- [x] 设置/主页/屏幕测试表驱动与共享样式（`ui_theme` + 各页面）。
- [x] HAL 边界整理
  - 新增 `input_types.h`、`settings_types.h` 作为 UI/端口共享类型；`hal_input.h`、`hal_settings.h` 不再包含 ESP32 驱动头；`launcher_main.c` 仅使用 `hal_*` 初始化与显示刷屏，删除重复面板句柄路径。
- [x] 背光/设置状态收敛为 RAM 缓存 + 防抖持久化。
- [x] `sdcard.c` 排序/清理修复（SD 4-bit 模式因板级走线不支持且会导致开机白屏，已回退保持 1-bit；文档记录为硬件验证项）。
- [x] 代码清理：删除未使用状态、重复样式调用、过时注释与冗余的 `preview_audio` 热路径日志。

## P3 — 配置与硬件相关项

- [x] `launcher/sdkconfig` + `sdkconfig.defaults`
  - 编译优化从 Debug 切换到 `CONFIG_COMPILER_OPTIMIZATION_PERF`（`-O2`）；
  - 启用 PSRAM（`CONFIG_SPIRAM`、Quad、40 MHz、`USE_CAPS_ALLOC`、`IGNORE_NOTFOUND`），代码通过 `heap_caps_malloc(MALLOC_CAP_SPIRAM)` 优先使用，找不到时自动回退内部 RAM。
- [x] `preview_text` / `audio` 大缓冲优先 PSRAM，小对象仍走内部 RAM。
- [ ] 需硬件验证（不擅自改默认）：
  - SD 卡 4-bit 模式（`sdcard.c` 保持 1-bit；实测启用 4-bit 会导致开机白屏，已回退）；
  - 音频任务栈最终尺寸（当前 28 KB，可用 `uxTaskGetStackHighWaterMark` 实测后下调）；
  - 开启 PSRAM 后若出现启动异常，可移除 `CONFIG_SPIRAM=y` 并保留代码回退逻辑（`IGNORE_NOTFOUND` 已降低风险）。

---

## 验证

- 固件：`idf.py -C launcher build`（ESP-IDF v5.5.4，PowerShell）。
- 模拟器：`cmake --build launcher/sim/build --config Release`。
- 变更文件清单与构建结果记录在此文档底部。

### 构建记录

- 基线：固件与模拟器均构建通过（`launcher.bin = 0x109160 ≈ 1.04 MiB`，默认 `-Og`，PSRAM 关闭）。
- 优化后：
  - 固件 `idf.py -C launcher build`：通过，无代码告警；`launcher.bin = 0x1185f0 ≈ 1.09 MiB`（仍远小于 launcher 的 2 MiB 分区）。
  - `sdkconfig` / `sdkconfig.defaults`：`CONFIG_COMPILER_OPTIMIZATION_PERF=y`（`-O2`）、`CONFIG_SPIRAM=y`（Quad / AUTO / 40 MHz / `USE_CAPS_ALLOC` / `IGNORE_NOTFOUND`）。
  - 模拟器 `cmake --build build --config Release`：通过。

### 自动化验证结果（已执行）

- **设备端（COM6，真实 ESP32-D0WD-V3）**：
  - 使用 `python docs/verify_device.py --port COM6 --flash --cycles 3 --hold-ms 1500`，按应用分区地址 `0x10000` 刷入 `launcher/build/launcher.bin`（保留 bootloader/分区表/NVS 与 Retro-Go 固件）。
  - 连续 3 次复位启动全部 PASS：
    - `esp_psram: Found 8MB PSRAM device` / `PSRAM initialized` / `SPI SRAM memory test OK` / `Adding pool of 4096K of PSRAM memory`；
    - `launcher: Hardware init ok: psram=4096KB free_heap=4236KB`；
    - `hal-sdcard: SDCard mounted at /sd` / `launcher: Storage mounted`；
    - `launcher: LAUNCHER_READY page=0 free_heap=4182KB psram=4096KB`，就绪后持续 1.5 s 无 panic/重启。
  - 注：ESP32 地址空间限制，8 MB PSRAM 中映射 4 MB （日志 `Virtual address not enough for PSRAM ... 4MB is mapped`），属正常预期。
  - 顺带修复了 `gamepad.c` 对输入专用引脚（GPIO34/35/36）开启内部上拉导致的 GPIO 驱动错误日志（这些引脚本来也没有内部上拉）。
- **PC 模拟器 UI 流程（无窗口 SDL dummy）**：
  - 新增 `docs/verify_sim.py`，通过 `LAUNCHER_SIM_AUTOPLAY` 注入按键脚本，自动跑：主页 → 文件管理 → 文本预览翻页 → BMP 预览 → 音频预览（暂停/后台）→ 返回主页（音乐磁贴）→ 设置（切换主题）→ 屏幕测试（切换至 Gamut 懒构建并返回）→ 返回主页 → 再次进入文件管理。
  - 执行 `python docs/verify_sim.py`：**PASS**（`enterFiles=2, textOpen=1, bmpOpen=1, audioStart>=1, enterSettings=1, fmCreate=5`）。
  - 自动化过程中发现并修复了 `ui_home.c` 的事件掩码问题：LVGL 9 事件回调 filter 只能为单个事件码或 `LV_EVENT_ALL`，不能按位或多个事件码，否则回调不会触发。

### 实施说明与遗留项

- 已实现：音频常驻任务 + 代际号取消（避免任务切换竞态）、Q15 音量、EQ 有效频段/采样率、MP3 低水位批量读取、seek 合并、ID3 复用缓冲/跳过 APIC、设置防抖持久化、文件管理器单遍扫描与元数据缓存、共享名列表原地复用（零拷贝）、BMP 多行缓存与内联解码、文本窗口缓存与去除 `raw_after`、共享主题样式（切换不重建页面）、HAL 类型与初始化边界整理、PSRAM 大缓冲优先分配。
- **2026-06 追加改动**：固件与模拟器构建通过；`docs/verify_sim.py` PASS；新增“插电时永不熄屏”设置（默认开启，NVS `keep_chg_on`；超时后插电时进入半熄屏状态，自动降到最低亮度 10%，等效熄屏、按键仅唤醒并吞掉首次按键、恢复原亮度；原亮度已不高于 10% 则不再降低；未插电仍正常熄屏）；默认熄屏前增加 1 s 渐变调暗半熄屏阶段，期间按键取消熄屏并恢复亮度；半熄屏期间音乐播放器内容（含技术信息滚动）继续更新，彻底熄屏后停止刷屏与滚动动画；修复设置页第一项 Back 返回主页后因残留 A 键重新进入设置的问题；SD 卡 4-bit 尝试导致开机白屏，已回退为 1-bit。
- 仍需真机人工/进一步验证（未擅自改变硬件行为）：
  - SD 卡 4-bit 模式：`sdcard.c` 保持 `width=1`，4-bit 会导致白屏，已撤销；
  - 音频任务栈 28 KB 是否可进一步下调（可用 `uxTaskGetStackHighWaterMark` 实测）；
  - 真实按键手感、音频听感与长时间播放稳定性（本次自动化只覆盖启动链路与模拟器 UI 流程；真机按键需人工或外接 GPIO 夹具测试）。
