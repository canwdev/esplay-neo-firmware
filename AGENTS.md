# AGENTS.md

本文档供 AI 编码代理（Claude Code、Codex 等）在本仓库中工作时参考。

## 项目概述

ESPlay Neo 固件——面向 **ESPlay Micro** 掌机（ESP32、320×240 ILI9341 屏幕、I2S 音频、SD 卡、8MB PSRAM）的 ESP-IDF LVGL 启动器。基于 pebri86/esplay-retro-emulation 分支重构而来。

- **ESP-IDF 固件**：面向 **ESPlay Micro**（`CONFIG_ESPLAY_MICRO_HW=y`）的 **LVGL 启动器**，不是多模拟器发行版。
- **唯一应用工程**：`launcher/`（在 `launcher/` 目录执行 `idf.py build`）。
- **界面**：LVGL 9.4；320×240 ILI9341 RGB565；双局部缓冲（`LCD_WIDTH * LCD_HEIGHT / 10` × 2，各约 15KB）。
- **界面架构**：单屏 SPA——共用 `g_ui.screen`（`ui_app.h`），切换页面时用 `lv_obj_clean()` 清空并重建；页面枚举为 `PAGE_HOME` / `PAGE_FILES` / `PAGE_SETTINGS` / `PAGE_SCREEN_TEST`。
- **输入**：LVGL 按键输入设备（主页/设置）配合 LVGL 定时器轮询（文件管理器、预览、背光），见 `input_bridge.c`。

## 构建环境（当前 Windows 机器）

已配置可直接使用的 ESP-IDF 环境，日常通过仓库内置脚本加载：

| 项目 | 路径 |
|---|---|
| 本仓库 | `D:\Projects\dev-hardware\esplay-neo-firmware` |
| Retro-Go 源码 | `D:\Projects\dev-hardware\retro-go` |
| ESP-IDF v5.5.4 | `D:\Projects\tools\esp-idf-v5.5.4` |
| 工具链与 Python 虚拟环境 | `%USERPROFILE%\.espressif` |
| 基础 Python 3.14.4 | `C:\Program Files\Python314` |
| 环境加载脚本 | 仓库根目录 `activate-idf.ps1`、`activate-idf.cmd` |

- 必须在 **PowerShell 或命令行（CMD）** 中构建，**不要使用 Git Bash / MSYS2**（ESP-IDF 会拒绝运行）。
- `activate-idf.ps1` 用于在当前 PowerShell 会话中加载环境；`activate-idf.cmd` 双击或运行后会打开已加载环境的命令行窗口。
- `managed_components/`（`lvgl 9.4.0`、`esp_lcd_ili9341 2.0.2` 等）已随仓库附带，可离线编译。
- ESP-IDF 归档不含 `.git`，启动时出现 `Git version unavailable, reading from source` 属正常提示。
- 当前设备串口为 **COM6**（CH340，芯片 ESP32-D0WD-V3）；端口以实际连接为准。`docs/bundle/flash.py` 中的 `PORT` 已改为 `COM6`。

## 构建命令

### ESP32 固件（ESP-IDF v5.5.x，如 v5.5.4）

```powershell
# 每次新开终端先加载环境（在仓库根目录执行）
cd D:\Projects\dev-hardware\esplay-neo-firmware
. .\activate-idf.ps1

cd launcher
idf.py build                  # 全量或增量构建
idf.py fullclean              # 修改分区表或 sdkconfig.defaults 后执行
idf.py -p COM6 flash          # 全量烧录
idf.py -p COM6 app-flash      # 仅烧录应用分区（界面快速迭代）
idf.py -p COM6 monitor        # 串口监视（Ctrl+] 退出）
idf.py -p COM6 flash monitor
idf.py menuconfig             # 图形化配置
```

**一行完成构建与烧录（PowerShell）：**

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware
. .\activate-idf.ps1
idf.py -C launcher -p COM6 build app-flash
```

> 新机器首次构建约 3~8 分钟，之后增量构建较快。构建产物位于：
> `launcher/build/launcher.bin`（当前约 0x109160 / 1.04 MiB）、
> `launcher/build/bootloader/bootloader.bin`、
> `launcher/build/partition_table/partition-table.bin`、`launcher/build/ota_data_initial.bin`。
> 构建启动器时，`check_sizes.py` 可能警告 `prboom-go`/`fmsx` 两个 1MB 分区放不下 launcher.bin；这不影响启动器烧录，仅在烧录对应 Retro-Go 固件时需要关注。

### Retro-Go 固件（独立仓库：`D:\Projects\dev-hardware\retro-go`）

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware
. .\activate-idf.ps1
cd D:\Projects\dev-hardware\retro-go
python rg_tool.py --target esplay-micro build
```

产物位于各应用的 `build/` 子目录（`retro-core.bin`、`prboom-go.bin`、`gwenesis.bin`、`fmsx.bin`）。预编译 `.bin` 文件与一键烧录脚本见 `docs/bundle/`，执行 `python docs/bundle/copy.py` 可从构建产物刷新。

### 电脑端模拟器（独立 CMake 工程，不使用 ESP-IDF）

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware\launcher\sim
cmake -S . -B build
cmake --build build --config Release
.\build\Release\launcher_sim.exe
```

首次配置需联网通过 CMake 的 FetchContent 拉取 SDL2 2.30.10 与 LVGL 9.4.0；需要 MSVC（安装 VS Build Tools 即可）或 Ninja。详见 `docs/SIMULATOR.md`。

### 字体重新生成（源字体文件变化时）

需要 Node.js 与 pnpm：

```powershell
cd launcher\scripts
pnpm i
node merge_fonts.mjs    # 合并字体源文件
node regen_font.mjs     # 生成 main/fonts/ui_font_esplayfont.c
```

### QEMU 模拟

`idf.py qemu monitor` 仅能验证启动、分区、串口、调试，**不能**验证 ILI9341、GPIO 手柄、I2S 音频。

## 架构

### HAL 分层与移植结构

```
launcher/main/        界面逻辑（ui_*、file_manager、input_bridge、preview/）
    ↓ 只包含
launcher/hal/         可移植的硬件抽象头文件（hal_audio.h、hal_display.h 等）
    ↓ 由以下实现
launcher/port/esp32/  ESP32 实现（定义 TARGET_ESP32 时编译）
launcher/port/sim/    电脑端桩实现（定义 TARGET_SIM 时编译）
```

- **界面代码只能包含 `hal/` 与 `platform_*` 头文件**，不得直接包含 SDL 或 ESP 驱动头文件。
- `launcher_main.c` 是例外：初始化阶段仍直接调用底层驱动（`lcd_init`、`gamepad_init`、`audio_init`）。初始化后通过 `hal_display_set_panel()` 把面板句柄桥接到硬件抽象层，供显示代码调用 `hal_display_flush()`。
- 通过 `TARGET_ESP32` / `TARGET_SIM` 宏在编译期区分平台。

### 界面架构（单屏 SPA）

- 所有页面共用 `g_ui.screen`（定义在 `ui_app.h`）。
- 页面切换时对屏幕执行 `lv_obj_clean()`，再重建目标页面。
- 页面：`PAGE_HOME` → `PAGE_FILES` → `PAGE_SETTINGS` → `PAGE_SCREEN_TEST`。
- 主页磁贴：**文件管理** / **音乐播放器**（恢复音频预览的前台会话）/ **设置**。
- 输入：LVGL 按键输入设备加 LVGL 定时器轮询，见 `input_bridge.c`。

### 预览系统（可扩展）

各类预览在 `preview/preview_registry.c` 中注册为 `preview_app_t` 结构体，生命周期钩子包括 `can_open`、`open`、`close`、`on_key`、`on_timer`、`current_path`。

当前已注册：音频（`preview_audio/`：MP3/WAV、ID3 标签、LRC 与内嵌歌词、播放列表、均衡器预设、界面）、文本（UTF-8/GB2312）、BMP 图片、**模拟器**（`preview_emulator.c`，仅 `TARGET_ESP32`，通过 OTA 多分区启动 Retro-Go 子固件）。

### ROM 启动（OTA 多分区）

ROM 通过 ESP32 的 OTA 多分区机制切换到 Retro-Go 子固件运行，ROM 文件始终保留在 SD 卡上。详见 [`docs/RETRO-GO.md`](docs/RETRO-GO.md)。

- 引导程序使用 Retro-Go 的版本（支持 PSRAM）。
- 启动参数通过 `/sd/retro-go/config/boot.json` 传递。

### 主要源码目录

| 路径 | 用途 |
|---|---|
| `launcher/main/` | 界面、文件管理器、输入、预览调度与注册 |
| `launcher/main/preview/preview_audio/` | 音频预览与播放器：核心、播放列表、歌词、ID3 标签、界面 |
| `launcher/hal/` | 可移植硬件抽象头文件 |
| `launcher/port/esp32/` | ESP32 硬件抽象实现 |
| `launcher/port/sim/` | 模拟器硬件抽象（SDL2、POSIX、Win32 兼容层） |
| `launcher/sim/` | 独立的电脑端模拟器 CMake 工程 |
| `launcher/scripts/` | 字体合并与生成工具 |
| `esplay-sdk/hal-drivers/` | ESP32 底层驱动（屏幕、手柄、音频、PSRAM、SD 卡、均衡器、ID3、设置） |
| `docs/bundle/` | 预编译完整 `.bin` 固件包、烧录与复制脚本、说明文档 |

## 当前功能

- **主页**：文件管理、音乐播放器、设置三个磁贴。
- **文件管理器**（`file_manager.c`）：虚拟滚动、删除、各类预览（音频/文本/BMP/模拟器）；`FM_MAX_ENTRIES` 与 `AUDIO_PLAYLIST_MAX` 均为 **512**；打开预览前释放 `s_entries` 以腾出堆内存。
- **音频播放器**（`preview/preview_audio/`）：支持 MP3/WAV，显示 ID3 标签，支持 LRC 与内嵌歌词，支持播放列表与切歌、暂停与恢复，提供均衡器预设（正常、低音增强、高音增强、人声、摇滚、低音削减，3 段双二阶滤波器），可后台播放并恢复会话；模拟器中不实际发声（桩实现）。
- **文本预览**：支持 TXT 等格式，按 UTF-8 / GB2312 分页显示。
- **图片查看**：支持 BMP（`preview_bmp.c`）。
- **模拟器启动**（`preview_emulator.c`）：按扩展名写入 `boot.json` 并调用 `esp_ota_set_boot_partition` 切换至对应 Retro-Go 分区后重启。
- **设置**（`ui_settings.c`）：亮度、音量、均衡器、**16** 套主题（`UI_THEME_COUNT`）、自动熄屏、重启、屏幕测试，以及存储、电池、关于信息。
- **背光**（`ui_backlight.c`）：超时自动熄屏，任意按键唤醒并吞掉首次按键。
- **音频硬件（ESP32）**：I2S 时钟 BCK=IO26、声道选择 WS=IO25、数据输出 DOUT=IO19，功放使能 AMP_SHDN=IO4（高电平开启功放；GPIO4 不是 I2S 数据输入）。见 `sdkconfig.defaults`。
- **不包含**：多应用 AppFS、通过 WiFi/HTTP 传输 ROM、独立的音乐页面模块（音乐功能由 `preview_audio` 实现，主页的音乐播放器磁贴用于恢复会话）。

## 分区表

`launcher/partitions.csv` 与 Retro-Go 共用统一的 OTA 布局（详见 [`docs/RETRO-GO.md`](docs/RETRO-GO.md)）：

```csv
# 名称,        类型, 子类型,  偏移,     大小,     标志
nvs,          data, nvs,     0x9000,   0x4000,
otadata,      data, ota,     0xD000,   0x2000,
phy_init,     data, phy,     0xF000,   0x1000,
launcher,     app,  ota_0,   0x10000,  0x200000,
retro-core,   app,  ota_1,   0x210000, 0x200000,
prboom-go,    app,  ota_2,   0x410000, 0x100000,
gwenesis,     app,  ota_3,   0x510000, 0x200000,
fmsx,         app,  ota_4,   0x710000, 0x100000,
```

- 分区表偏移为 `0x8000`；模拟器分区（OTA_1 至 OTA_4）为可选项，不刷入时启动器可独立使用。
- 模拟器固件刷入偏移：`retro-core` `0x210000`、`prboom-go` `0x410000`、`gwenesis` `0x510000`、`fmsx` `0x710000`；支持 PSRAM 的 Retro-Go 引导程序位于 `0x1000`。
- 修改 `partitions.csv` 或 `sdkconfig.defaults` 后必须全量清理并全量烧录（`idf.py fullclean build flash`）；日常界面迭代只需 `app-flash`。

## 配置说明

- `launcher/sdkconfig.defaults`——默认配置项：
  - 16MB Flash；`CONFIG_ESPTOOLPY_HEADER_FLASHSIZE_UPDATE=n`（否则 `idf.py qemu merge_bin` 会失败）
  - I2S 与功放引脚（见上）
  - `CONFIG_ESP_WIFI_ENABLED=n`（不编译 WiFi 协议栈）
  - FATFS 使用 UTF-8 编码并开启长文件名堆分配（支持非 ASCII 长文件名）
  - LVGL：`CONFIG_LV_USE_CLIB_MALLOC=y`、`CONFIG_LV_BUILD_EXAMPLES=n`、`CONFIG_LV_BUILD_DEMOS=n`、`CONFIG_LV_USE_BMP=y`
  - `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`
  - `CONFIG_PARTITION_TABLE_CUSTOM=y`、`CONFIG_PARTITION_TABLE_OFFSET=0x8000`
- `launcher/partitions.csv`——分区表定义。
- `launcher/sdkconfig`——本地覆盖文件（已随仓库提交）。注意：当前 `sdkconfig` 中 `CONFIG_ESP_WIFI_ENABLED=y`，与 `sdkconfig.defaults` 的 `n` 不一致；如需按默认值构建，先备份或删除 `sdkconfig` 让 ESP-IDF 重新生成，或用 `menuconfig` 手动统一。未要求时不要随意改动 `sdkconfig`。
- 组件依赖：`launcher/main/idf_component.yml`（`lvgl/lvgl ^9.4.0`）、`esplay-sdk/hal-drivers/idf_component.yml`（`espressif/esp_lcd_ili9341 ^2.0.2`）。
- `main/CMakeLists.txt`：`REQUIRES esp_timer hal-drivers lvgl nvs_flash spi_flash`，并维护源文件列表（新增 `.c` 文件需同步加入）。

## 已移除的功能——除非用户明确要求，否则不要恢复

| 已移除功能 | 说明 |
|---|---|
| **多应用 AppFS 引导程序** | 仓库中不含 `launcher/bootloader_components/` |
| **WiFi、HTTP 与 TLS** | 不含热点、文件服务器与网络协议栈；`sdkconfig.defaults` 设置 `CONFIG_ESP_WIFI_ENABLED=n`（当前提交的 `sdkconfig` 为例外，见上） |

## 发布流程

1. **构建与验证**
   - 加载 ESP-IDF 环境后执行 `idf.py -C launcher build`。
   - 运行 `python docs/verify_sim.py` 回归。
2. **准备整合包**
   - 运行 `python docs/bundle/copy.py` 复制 `launcher.bin`、分区表与 OTA 数据。
   - 确认 `docs/bundle/bootloader.bin` 是支持 PSRAM 的 Retro-Go bootloader；若本地 Retro-Go 构建产物缺失，保留上一个发布包中的 `bootloader.bin`，不要用 launcher 的回退 bootloader 覆盖。
   - 确认 `docs/bundle/` 下 Retro-Go 模拟器固件为本次要发布的版本。
3. **更新文档**
   - 更新 `CHANGELOG.md`、`README.MD` / `README-en.MD`、截图与 `docs/bundle/README.md`。
4. **提交与打标签**
   - 提交改动并推送 `neo/main`。
   - 创建版本标签（如 `v1.0.3`）并推送到 `origin`。
5. **创建 GitHub Release**
   - 将 `docs/bundle/` 打包为 `bundle.zip`（压缩包内顶层目录为 `bundle/`，与上一个发布一致）。
   - Release 说明由“简化刷入步骤 + 对应版本的 CHANGELOG”组成；`docs/bundle/README.md` 保留完整说明，不直接作为 Release 说明。
   - 执行 `gh release create <tag> bundle.zip --title <tag> --notes-file <临时说明文件> --target neo/main`。
   - 如需更新已上传资产，使用 `gh release upload <tag> bundle.zip --clobber`。

## 编码约定

- **改动保持最小**；不恢复已删除的模块。
- 使用 **LVGL 9 接口**；ESP-IDF 5.x 中需显式检查 `esp_err_t` 返回值。
- **跨平台**：界面代码只通过 `hal_*` 与 `platform_*` 访问硬件；模拟器分支使用 `#ifdef TARGET_SIM`。
- **SD 卡路径拼接**：使用 `strlcpy`、`strlcat` 或 `fm_build_path`，避免长路径 `snprintf` 触发 `-Wformat-truncation` 警告。
- 音频格式判断集中在 `file_manager.c`（`fm_is_audio_filename()` 等）；新增格式需同步更新注册表、播放列表与界面。

## 内存参考

- 启动器固件约 **0x109160（约 1.04 MiB，1,085,792 字节）**；LVGL 双缓冲各约 15KB。
- 堆峰值：文件列表 `s_entries` 约占 66KB（512 项，每项约 130 字节）；打开预览前会释放以腾出堆内存。
