# 电源管理交接说明（POWER HANDOFF）

本文记录 ESPlay Micro 电源管理、充电状态灯和电池百分比检测的排查结论、已实施改动及遗留问题，供后续维护参考。

## 1. 硬件接口与软件映射

| 功能 | 引脚/接口 | 方向 | 说明 |
|---|---|---|---|
| 状态 LED | `LED1 = GPIO13` | 输出 | 固件控制的板载状态灯，不是充电 IC 的 CHRG 灯 |
| USB 插入检测 | `USB_PLUG_PIN = GPIO32` | 输入，无内部上拉，高有效（代码/实测） | 高电平表示 USB 已接入；未插电时由外部电路拉低，内部上拉会抬高未插电电平导致误判 |
| 充电状态检测 | `CHRG_STATE_PIN = GPIO33` | 输入，上拉，低有效 | 充电中为低，停止/充满为高 |
| 电池电压采样 | `ADC_PIN = ADC1_CHANNEL_3`（GPIO39） | 模拟输入 | 100k/100k 分压，软件乘 2.0 |
| 板载 FULL/CHRG 指示灯 | 充电 IC 状态输出 | 硬件直驱 | 由充电 IC 控制，ESP32 只能通过 GPIO33 读取 CHRG 状态，不能直接控制灯 |

注意：

- `getChargeStatus()` 读取的是硬件原始状态，未做滤波：
  - USB 不在位：`NO_CHRG`
  - USB 在位且 CHRG 为低：`CHARGING`
  - USB 在位且 CHRG 为高：`FULL_CHARGED`
- 实测接 USB 串口时 `power: charger usb=1 chrg=1`，确认 GPIO32 为高电平表示 USB 在位。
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
- 将 USB 在位与充电/满电状态解耦：
  - 新增独立的 `s_usb_present` 防抖（上电默认 false，需要连续 2 次采样确认），在 USB 稳定在位后才根据 CHRG 推导 `CHARGING` / `FULL_CHARGED`。
  - `battery_state` 增加 `usb_present` 字段，供 HAL 输出 `hal_battery_t.plugged`。
  - 充电状态变化时输出 `charger usb=.. chrg=.. stable_usb=.. raw=.. final=..` 日志，便于真机核对引脚极性与状态跳变。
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
  - `hal_battery_t` 增加 `full` 与 `plugged` 字段。
  - `charging` 只表示正在充电；充满单独由 `full` 表示；`plugged` 只表示 USB 在位（已防抖）。
- `launcher/port/esp32/hal_power_esp.c`
  - `CHARGING` → `charging = 1`
  - `FULL_CHARGED` → `full = 1`
  - `usb_present` → `plugged = 1`
- `launcher/port/sim/hal_power_stub.c`
  - 同步初始化 `full = 0`、`plugged = 0`，并支持 `LAUNCHER_SIM_BATTERY_*` 环境变量用于低功耗自动回归。
- `launcher/main/ui_backlight.c`
  - 插电判断只用 `bat.plugged`，不再把 `charging || full` 当成插电，避免满电锁存或 CHRG 抖动在熄屏后点亮屏幕。
  - 真熄屏状态下仅在防抖后的“未插电 → 插电”边沿唤醒一次，不做每秒电平轮询唤醒。
  - `ui_backlight_refresh_timeout()` 只刷新已亮屏幕的超时，不再把熄屏/半熄屏直接切回亮屏。
- `launcher/main/input_bridge.c`
  - 熄屏/半熄屏唤醒在底层手柄两次一致采样防抖后立即响应，不再叠加应用层第二次轮询确认；唤醒后仍吞掉首次按键。
- `launcher/main/ui_chrome.c`
  - 充电中显示充电符号；充满时显示满电图标。
- `launcher/main/ui_settings.c`
  - 状态区分 `Charging` / `Fully charged` / `Discharging`。

### 验证

- ESP-IDF 固件构建通过：`idf.py -C launcher build`。
- 电脑模拟器构建通过：`launcher_sim.exe`。
- `python docs/verify_sim.py`：PASS。
- `python docs/verify_power.py`：PASS，覆盖：
  - 真熄屏自动切歌不加载音乐元数据，亮屏后再加载；
  - 未插电但存在满电/充电标志时，熄屏后不再误唤醒；
  - USB 在位时保持插电半熄屏。
- 已通过 `idf.py -C launcher -p COM6 app-flash` 烧录到设备，并用 `python docs/verify_device.py --port COM6` 连续复位启动验证通过。
- 真机串口日志确认接 USB 时 `charger usb=1 chrg=1`，`stable_usb` 防抖后进入 `final=1`（充满），插电时进入半熄屏。
- 未插电长时间熄屏观察仍需实机断电/拔线复测（无法在 USB 串口供电时同时验证）。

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

## 6. 省电优化待办与当前进度

### 6.1 暂停音乐与功放现状

- 外放功放在按下暂停时已由 `audio_pause()` 关闭（`AMP_SHDN = GPIO4` 拉低）。
- 短暂停继续以静音喂 I2S，避免耳机路径噪声；暂停 30 秒，或真熄屏暂停 15 秒后，音频任务在安全点淡出/排空并 teardown I2S（释放 APLL），关闭音频文件并阻塞等待恢复。
- 恢复时重开文件，WAV 按字节位置定位、MP3 按保存的时间 fast-seek 并重建 I2S 淡入；MP3 定位是近似帧级恢复，需真机听测确认无明显跳音。

### 6.2 当前省电调度

- LVGL tick 使用 `lv_tick_set_cb()` 读取系统时间，不再使用 10ms 周期 `esp_timer` 中断。
- 游戏手柄底层轮询随状态调整：亮屏 10ms、半熄屏/真熄屏 50ms；主循环同步采用 20/50/50ms 节拍。真熄屏从 120ms 缩短到 50ms，以提高短按唤醒可靠性。
- 真熄屏时主循环跳过 `lv_timer_handler()`，因此停止 LVGL 渲染/动画/UI 定时器；输入与音频会话仍以低频节拍处理，保障唤醒及自动切歌。
- 电池监控亮屏每秒运行，真熄屏未插电时每 5 秒运行、USB 在位时每秒运行；SD 活动会即时通知监控任务，并在 BUSY 保持窗口内以 50ms 节拍维护状态灯闪烁。
- `audio_meta` worker 使用事件量同步，无请求或等待亮屏时阻塞，不再 20ms 空轮询。
- ILI9341 真熄屏进入 Display Off + Sleep In；DFS 上限 160MHz、下限 80MHz。屏幕亮着或半熄屏时持有 `ESP_PM_NO_LIGHT_SLEEP`，只有真熄屏才允许 Tickless Idle 自动 light sleep，避免可见背光期间睡眠导致闪烁。

### 6.3 优先级待办

- **P0-1 真熄屏关闭 ILI9341 显示并进入 Sleep In**（已实现，待真机验证）
  - `esplay-sdk/hal-drivers/lcd.c` / `include/lcd.h` 新增 `lcd_set_power(bool)`：关屏时执行 Display Off + `SLPIN 0x10`；唤醒时执行 `SLPOUT 0x11` 并等待 120ms 后 Display On。背光设为 0 时停止 LEDC 输出，LEDC 优先使用 `RC_FAST` 8-bit，降低 DFS 对 PWM 的影响。
  - `launcher/hal/hal_display.h`、`launcher/port/esp32/hal_display_esp.c` 增加电源控制 HAL；`ui_backlight.c` 真熄屏时先关背光再让面板睡眠，唤醒时先等待面板恢复、再亮背光并 invalidate 全屏，避免白闪/显示旧帧。半熄屏状态不进入面板睡眠。
  - `launcher/port/sim/hal_display_sdl.c` 提供空实现，保持跨平台接口一致。
  - 验证：ESP-IDF `idf.py -C launcher build` 通过；模拟器构建通过；`docs/verify_sim.py` 与 `docs/verify_power.py` 均 PASS。尚需真机观察熄屏/唤醒画面与亮屏过程是否稳定。
- **P0-2 消灭高频空转与无效周期中断**（已实现）
  - `lv_tick_set_cb()` 取代周期 esp_timer；元数据 worker 改事件阻塞；手柄与电池监控按屏幕状态动态降频。
- **P0-3 真熄屏冻结 LVGL 刷新与 UI 定时器**（已实现）
  - 真熄屏不再调用 `lv_timer_handler()`；暗屏输入/插电/音频会话由 50ms 主循环节拍处理；唤醒路径恢复 LVGL 并 invalidate 全屏。
- **P1-1 开启 `CONFIG_PM_ENABLE` 与 DFS**（已实现）
  - `sdkconfig.defaults` 启用 PM；运行时配置 max 160MHz / min 80MHz；图像解码期间申请 CPU_FREQ_MAX 锁。
- **P1-2 音乐长时间暂停自动挂起（Audio Suspend）**（已实现，待真机听测）
  - 短暂停维持静音；超过 30 秒或熄屏暂停超过 15 秒后，安全点 fade/drain、teardown I2S、关闭文件并阻塞音频任务；恢复时重开并 seek 到记录位置后淡入。
- **P1-3 Tickless Idle + Auto Light Sleep**（已实现）
  - `CONFIG_FREERTOS_USE_TICKLESS_IDLE=y`、`CONFIG_PM_ENABLE=y` 与 `light_sleep_enable=true`；亮屏/半熄屏持有 `ESP_PM_NO_LIGHT_SLEEP`，真熄屏释放锁；真熄屏手柄扫描 50ms，支持扩展芯片按键周期唤醒。
- **P2-1 超长空闲自动 Deep Sleep**（按用户要求不做）
- **P2-2 插电充电低功耗模式**（按用户要求不做）
- **P3-1 避免无效 SD/UI 活动**（已实现）
  - 外部封面查找收敛为 `cover.jpg` / `cover.png`，嵌入式 ID3 封面仍优先；同目录命中/未命中缓存 60 秒，文件失效时重新探测；
  - 切歌路径更新先做内存延迟合并，亮屏静置 5 秒或暂停/退出时写入 NVS；底层 NVS 延迟提交继续合并写入。

### 6.4 说明

- P0-1 至 P1-3 与 P3-1 已按待办完成，P2-1/P2-2 按用户要求不实施。已完成 ESP-IDF、模拟器构建及 `verify_sim.py` / `verify_power.py` 回归；所有新增电源管理、熄屏唤醒与 Audio Suspend 行为都还需真机测试，未执行烧录。
