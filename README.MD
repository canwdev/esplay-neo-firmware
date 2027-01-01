# ESPlay Neo Firmware

中文 · [English](./README-en.MD)

![screenshot](./docs/screenshots.png)

面向 **ESPlay Micro** 的固件：SD 卡文件管理、音频/文本预览与系统设置。

> **项目现状与开发约束请以 [AGENTS.md](AGENTS.md) 为准**（功能范围、构建说明、PC Simulator 入口等）。本 README 仅作快速上手。

### 功能

- **文件管理** — 浏览 SD 卡、虚拟滚动、删除
- **游戏模拟器**（可选）— 整合 [retro-go](https://github.com/canwdev/retro-go-esplay-micro)，选中 ROM 自动启动模拟器，详见 [docs/RETRO-GO.md](docs/RETRO-GO.md)
- **音乐播放器** — WAV/MP3，支持封面、歌词、后台播放与元数据解析开关
- **文本阅读器** — TXT 等支持格式，UTF-8 / GB2312
- **图片查看器** — BMP / JPG / PNG / GIF
- **设置** — 亮度、对比度、音量、Music Metadata、主题、熄屏、插电常亮、重启、LCD 测试
- **中日韩字体**（Vonwaon 12px）
- **PC 模拟器**（可选）— 桌面端 UI 开发，见 [docs/SIMULATOR.md](docs/SIMULATOR.md)

### 构建

**环境**：ESP-IDF **v5.5.x**（推荐 v5.5.4），目标板 **ESPlay Micro**。

```shell
# 克隆（含子模块）
git clone --recurse-submodules git@github.com:canwdev/esplay-neo-firmware.git
cd esplay-neo-firmware

# ESP-IDF: install + export（见官方文档）
# https://github.com/espressif/esp-idf/releases/tag/v5.5.4

# 编译并烧录
cd launcher
idf.py build
idf.py flash monitor
```

日常 UI 迭代可只烧 app 分区：`idf.py app-flash monitor`（详见 [AGENTS.md](AGENTS.md)）。

### 文档

| 文件                                             | 说明                                                              |
| ------------------------------------------------ | ----------------------------------------------------------------- |
| [AGENTS.md](AGENTS.md)                 | **主文档** — 项目现状、功能、分区、构建、编码约定、Simulator 指引 |
| [docs/RETRO-GO.md](docs/RETRO-GO.md)   | Retro-Go 模拟器整合原理与刷入指南                                  |
| [docs/SIMULATOR.md](docs/SIMULATOR.md) | PC Simulator 构建、按键、testdata                                 |
| [docs/FONT.md](docs/FONT.md)           | UI 字体生成与更新说明                                             |
| [docs/bundle/README.md](docs/bundle/README.md) | 预编译整合包与烧录脚本说明                                |
| [CHANGELOG.md](CHANGELOG.md)                     | 版本变更记录                                                       |

### 致谢

本仓库 Fork 自 [pebri86/esplay-retro-emulation](https://github.com/pebri86/esplay-retro-emulation)，感谢原作者及社区的工作。

本项目使用了以下开源库与资源：

| 项目 | 许可 | 用途 |
| ------------------------------------------------ | ------------ | ------------------------------------------ |
| [Retro-Go](https://github.com/canwdev/retro-go-esplay-micro) | GPL-2.0 | 可选模拟器子固件（Retro-Go 多模拟器整合） |
| [LVGL](https://github.com/lvgl/lvgl) 9.4.0 | MIT | 界面与图形组件（内置 lodepng、TJpgDec、AnimatedGIF） |
| [ESP-IDF](https://github.com/espressif/esp-idf) 5.5.x | Apache-2.0 | ESP32 固件框架（含 miniz、FreeRTOS 等） |
| [esp_lcd_ili9341](https://components.espressif.com/components/espressif/esp_lcd_ili9341) 2.0.2 | Apache-2.0 | ILI9341 LCD 驱动 |
| [minimp3](https://github.com/lieff/minimp3) | CC0 | MP3 解码 |
| [SDL2](https://github.com/libsdl-org/SDL) 2.30.10 | zlib | PC 模拟器窗口、输入与音频 |
| [VonwaonBitmap](https://github.com/wixette/VonwaonBitmap) | CC0 | 点阵字体（12px） |
| [Cubic 11](https://github.com/ACh-K/Cubic-11) | SIL OFL 1.1 | 点阵字体（12px） |
| [Montserrat](https://github.com/JulietaUla/Montserrat) | SIL OFL 1.1 | LVGL 回退字体与图标符号 |

字体生成脚本另使用 [lv_font_conv](https://github.com/lvgl/lv_font_conv)、[fonteditor-core](https://github.com/kekee000/fonteditor-core) 与 [opentype.js](https://github.com/opentypejs/opentype.js)。

[↑ 回到顶部](#esplay-neo-firmware)
