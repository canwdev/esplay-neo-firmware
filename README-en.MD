# ESPlay Neo Firmware

[中文](./README.MD) · English

![screenshot](./docs/screenshots.png)

Firmware for **ESPlay Micro** — SD card file browser, audio/text preview, and system settings.

> **See [AGENTS.md](AGENTS.md) for the authoritative project scope and dev constraints** (features, build notes, PC Simulator). This README is a quick start only.

### Features

- **Files** — browse SD card, virtual scroll, delete
- **Game Emulators** (optional) — integrated [retro-go](https://github.com/canwdev/retro-go-esplay-micro), select a ROM to auto-launch the emulator; see [docs/RETRO-GO.md](docs/RETRO-GO.md)
- **Preview** — WAV/MP3 (with cover art, lyrics, background playback and a metadata-parsing toggle), BMP/JPG/PNG/GIF images, text (UTF-8 / GB2312) in the file manager
- **Settings** — brightness, contrast, volume, Music Metadata, theme, screen off, keep-on-when-charging, reboot, LCD test
- **CJK font** (Vonwaon 12px)
- **PC Simulator** (optional) — desktop UI development; see [docs/SIMULATOR.md](docs/SIMULATOR.md)

### Build

**Requirements**: ESP-IDF **v5.5.x** (v5.5.4 recommended), target **ESPlay Micro**.

```shell
# Clone (with submodules)
git clone --recurse-submodules git@github.com:canwdev/esplay-neo-firmware.git
cd esplay-neo-firmware

# ESP-IDF: install + export (official docs)
# https://github.com/espressif/esp-idf/releases/tag/v5.5.4

# Build & flash
cd launcher
idf.py build
idf.py flash monitor
```

For faster UI iteration, flash app only: `idf.py app-flash monitor` (details in [AGENTS.md](AGENTS.md)).

### Docs

| File                                             | Description                                                               |
| ------------------------------------------------ | ------------------------------------------------------------------------- |
| [AGENTS.md](AGENTS.md)                         | **Main doc** — scope, features, partitions, build, conventions, Simulator |
| [docs/RETRO-GO.md](docs/RETRO-GO.md)           | Retro-Go emulator integration guide                                       |
| [docs/SIMULATOR.md](docs/SIMULATOR.md)         | PC Simulator build, keys, testdata                                        |
| [docs/FONT.md](docs/FONT.md)                   | UI font generation and update guide                                       |
| [docs/bundle/README.md](docs/bundle/README.md) | Prebuilt bundle and flashing scripts                                      |
| [CHANGELOG.md](CHANGELOG.md)                   | Version change log                                                        |

### Acknowledgements

This repository is forked from [pebri86/esplay-retro-emulation](https://github.com/pebri86/esplay-retro-emulation). Thanks to the original author and community.

It uses the following open-source libraries and assets:

| Project | License | Purpose |
| ------------------------------------------------ | ------------ | ------------------------------------------ |
| [Retro-Go](https://github.com/canwdev/retro-go-esplay-micro) | GPL-2.0 | Optional emulator sub-firmware (Retro-Go multi-emulator integration) |
| [LVGL](https://github.com/lvgl/lvgl) 9.4.0 | MIT | UI and graphics widgets (bundles lodepng, TJpgDec, AnimatedGIF) |
| [ESP-IDF](https://github.com/espressif/esp-idf) 5.5.x | Apache-2.0 | ESP32 firmware framework (includes miniz, FreeRTOS, etc.) |
| [esp_lcd_ili9341](https://components.espressif.com/components/espressif/esp_lcd_ili9341) 2.0.2 | Apache-2.0 | ILI9341 LCD driver |
| [minimp3](https://github.com/lieff/minimp3) | CC0 | MP3 decoding |
| [SDL2](https://github.com/libsdl-org/SDL) 2.30.10 | zlib | PC simulator window, input and audio |
| [VonwaonBitmap](https://github.com/wixette/VonwaonBitmap) | CC0 | Bitmap font (12px) |
| [Cubic 11](https://github.com/ACh-K/Cubic-11) | SIL OFL 1.1 | Bitmap font (12px) |
| [Montserrat](https://github.com/JulietaUla/Montserrat) | SIL OFL 1.1 | LVGL fallback font and icon symbols |

The font generation scripts additionally use [lv_font_conv](https://github.com/lvgl/lv_font_conv), [fonteditor-core](https://github.com/kekee000/fonteditor-core) and [opentype.js](https://github.com/opentypejs/opentype.js).

[↑ Back to top](#esplay-neo-firmware)
