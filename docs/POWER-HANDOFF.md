# 电源管理交接说明（POWER HANDOFF）

本文记录 ESPlay Micro 电源管理、充电状态灯和电池百分比检测的排查结论、已实施改动及遗留问题，供后续维护参考。

## 1. 硬件接口与软件映射

| 功能 | 引脚/接口 | 方向 | 说明 |
|---|---|---|---|
| 状态 LED | `LED1 = GPIO13` | 输出 | 固件控制的板载状态灯，不是充电 IC 的 CHRG 灯 |
| USB 插入检测 | `USB_PLUG_PIN = GPIO32` | 输入，上拉，低有效 | 低电平表示 USB 已接入 |
| 充电状态检测 | `CHRG_STATE_PIN = GPIO33` | 输入，上拉，低有效 | 充电中为低，停止/充满为高 |
| 电池电压采样 | `ADC_PIN = ADC1_CHANNEL_3`（GPIO39） | 模拟输入 | 100k/100k 分压，软件乘 2.0 |
| 板载 FULL/CHRG 指示灯 | 充电 IC 状态输出 | 硬件直驱 | 由充电 IC 控制，ESP32 只能通过 GPIO33 读取 CHRG 状态，不能直接控制灯 |

注意：

- `getChargeStatus()` 读取的是硬件原始状态，未做滤波：
  - USB 不在位：`NO_CHRG`
  - USB 在位且 CHRG 为低：`CHARGING`
  - USB 在位且 CHRG 为高：`FULL_CHARGED`
- CHRG 是充电 IC 的开漏状态节点，**不要把 GPIO33 改成输出高电平强行关灯**，否则可能与充电 IC 争抢电平，损坏引脚/充电 IC，并导致状态检测失效。

## 2. 充电灯异常的根因

实测现象：

- 设置页显示 `Status: Fully charged`、`Voltage: 4085 mV`、`Level: 97%`
- 屏幕亮着时，CHRG 灯常亮并有微弱闪烁
- 屏幕熄灭后 CHRG 灯熄灭，但会间歇性闪烁

结论：

1. **物理 CHRG 灯受充电 IC 控制，受系统负载影响。**
   - 屏幕亮时背光、ESP32、PSRAM、SPI 刷屏和 LVGL 持续耗电。
   - 充电 IC 的截止条件通常要求充电电流下降到设定值的一定比例（典型线性充电 IC 如 TP4056 类为 1/10 左右）。系统负载较大时可能一直无法截止，CHRG 保持点亮；恒流/恒压切换及负载波动会造成轻微闪烁。
   - 熄屏后背光关闭、负载下降，充电 IC 可以进入截止，CHRG 熄灭。
   - ESP32 和后台任务仍在运行，电池电压会缓慢下降或出现瞬态压降；低于再充阈值后充电 IC 短暂补电，因此偶尔又闪一下。

2. **固件显示“Fully charged”不代表充电 IC 当前一定处于截止状态。**
   - 该状态是固件在连续检测到充满后锁存的，目的是防止充电 IC 在满电附近回跳 `FULL_CHARGED` / `CHARGING` 时 UI 和状态灯抖动。
   - 锁存会一直保持到检测到 USB 拔出。
   - 原版 `esplay-retro-emulation` 的 `power.c` 中已有类似 `fixFull` 注释，明确提到 Li-ion 充电器会从 full 回到 charging；`5ce1644` 重构时删除了该锁存逻辑。

3. **百分比 97% 是线性公式的偏乐观结果。**
   - 当前公式：`(V - 3.4) / (4.1 - 3.4) * 100`
   - 4085 mV 计算为约 97.9%。
   - 锂电池电压曲线非线性；4.085V 静置电压通常只对应约 80%~85% 电量。带载或充电时测得的电压还会受到负载压降和充电电压影响，不能当作真实剩余容量。

## 3. 已实施改动

### `esplay-sdk/hal-drivers/power.c`

- 增加充电状态防抖与满电锁存：
  - 每秒采样一次原始充电状态。
  - 连续 2 次读到 `FULL_CHARGED` 后锁存为满电。
  - 锁存后忽略 `FULL_CHARGED` / `CHARGING` 回跳，直到检测到 USB 拔出（状态回到 `NO_CHRG`）。
  - 滤波后的状态供 `battery_level_read()`、状态灯和低电判断统一使用。
- 保留低电告警滞回：未插电时 `percentage <= 2` 触发，回到 `>= 5` 解除。
- 状态灯 GPIO13 优先级：
  1. SD/系统活动：4Hz 闪烁
  2. 有效充电中：常亮
  3. 低电告警：1Hz 闪烁
  4. 其他：熄灭
- ADC 校准配置补上 `.default_vref = 1100`（ESP32 未烧录 eFuse 校准值时需要）。
- `battery_level_read()` 增加互斥锁，保护 ADC 采样、滚动滤波和缓存，避免 UI 任务与电池监控任务并发读写。
- 保留 1 秒缓存、4 次 ADC 采样和 0.1 系数低通滤波。

### HAL 与 UI

- `launcher/hal/hal_power.h`
  - `hal_battery_t` 增加 `full` 字段。
  - `charging` 只表示正在充电；充满单独由 `full` 表示。
- `launcher/port/esp32/hal_power_esp.c`
  - `CHARGING` → `charging = 1`
  - `FULL_CHARGED` → `full = 1`
- `launcher/port/sim/hal_power_stub.c`
  - 同步初始化 `full = 0`。
- `launcher/main/ui_chrome.c`
  - 充电中显示充电符号；充满时显示满电图标。
- `launcher/main/ui_settings.c`
  - 状态区分 `Charging` / `Fully charged` / `Discharging`。

### 验证

- ESP-IDF 固件构建通过：`idf.py -C launcher build`
- 电脑模拟器构建通过：`launcher_sim.exe`
- 已通过 `idf.py -C launcher -p COM6 app-flash` 烧录到设备。
- 烧录后设备设置页可显示 `Fully charged`、电压和百分比；实测到上述屏幕亮/灭与 CHRG 灯行为。

## 4. 已知限制与后续可选项

| 问题 | 当前状态 | 可行方案 |
|---|---|---|
| 物理 CHRG 灯常亮/闪烁 | 软件无法直接关闭，只能降低负载间接影响 | 硬件增加 power-path；或调整充电 IC 截止/充电电流；或给 CHRG LED 增加可控开关 |
| 满电判断与物理灯不一致 | UI 使用锁存状态，物理灯跟随充电 IC | 如需显示真实充电 IC 状态，可另加调试字段，但正常 UI 不建议取消锁存以免闪烁 |
| 4085mV 显示 97% 偏高 | 仍使用 3.4~4.1V 线性映射 | 改为锂电池 OCV 分段曲线；带负载时进一步做滤波/回差 |
| 屏幕亮着充电可能无法截止 | 未实现充电低功耗模式 | 可参考旧固件充电界面：插电时降低背光亮度（如 30%）、降低 CPU 频率（如 80MHz）、关闭功放等，减少系统负载；但屏幕亮着时仍不保证 CHRG 熄灭 |
| 插电时电池快速补电/电压波动 | 属线性充电 IC 与系统负载共存的特性 | 硬件上使用带电源路径管理的充电方案 |

## 5. 构建与烧录

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware
. .\activate-idf.ps1

idf.py -C launcher build
idf.py -C launcher -p COM6 app-flash
```

模拟器：

```powershell
cd D:\Projects\dev-hardware\esplay-neo-firmware\launcher\sim
cmake --build build --config Release --target launcher_sim
```
