# ESPlay Neo Firmware + Retro-Go 整合包

## 快速刷入

1. 下载并解压 `bundle.zip`
2. 安装烧录工具：`pip install esptool`
3. 用 USB 连接 ESPlay Micro，运行：

```bash
python flash.py            # 默认 COM6
python flash.py COM3       # 指定串口
```

脚本会自动刷入 bootloader、分区表、OTA 数据、启动器和模拟器，完成后设备自动重启。

> 完整烧录偏移与分区布局见仓库 `docs/RETRO-GO.md`。

## SD 卡准备

在 SD 卡放入 ROM 文件（`/sd/roms/` 下按平台分类），`/sd/retro-go/` 会自动创建，可选放入 BIOS。

```
/sd/roms/
├── nes/ gb/ gbc/ sms/ gg/ pce/ snes/ md/
├── gw/ lnx/ col/ doom/ msx/
└── ...
```

## 使用方法

1. 上电进入启动器
2. 文件管理器中选中 ROM，按 **A** 启动模拟器
3. 模拟器中按 **Select + A** 退出并返回启动器

## 支持的模拟器

| 文件扩展名 | 模拟器 |
|---|---|
| `.nes` `.fc` `.fds` `.nsf` | NES / Famicom |
| `.gb` `.gbc` | Game Boy / Color |
| `.sms` `.sg` `.gg` | Master System / Game Gear |
| `.pce` `.lnx` `.gw` `.col` | PCE / Lynx / Game & Watch / ColecoVision |
| `.smc` `.sfc` | SNES |
| `.md` `.gen` | Mega Drive / Genesis |
| `.wad` | DOOM |
| `.mx1` `.mx2` `.dsk` | MSX |

---

- 固件版本变更见 [CHANGELOG.md](https://github.com/canwdev/esplay-neo-firmware/blob/neo/main/CHANGELOG.md)
- 更多历史包见 [GitHub Releases](https://github.com/canwdev/esplay-neo-firmware/releases)
