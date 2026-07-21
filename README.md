# zx

基于 **ESP32-S3** 的客制化桌面仪表盘。触摸屏主界面显示时间、电量与媒体状态，支持 Wi-Fi 联网、SNTP 校时，并通过 **KDE Connect** 局域网协议与手机/电脑配对，实现媒体控制与「查找设备」等功能。

## 功能特性

### 主界面（时钟仪表盘）

- 大字实时时钟与日期（连接 Wi-Fi 后经 SNTP 校时）
- 电池电量百分比与电压
- KDE Connect 在线/发现状态
- 媒体卡片：显示当前曲目/艺人，支持上一曲 / 播放暂停 / 下一曲
- 收到「查找本机」时蜂鸣提示，可一键停止
- 卡片式 4×3 布局（横屏 480×320），点按「设置」进入配置页

### 设置页

| 分页            | 功能                                                                                           |
| --------------- | ---------------------------------------------------------------------------------------------- |
| **WiFi**        | 开关、扫描热点、输入密码连接；凭证写入 NVS，支持自动重连                                       |
| **显示**        | 背光亮度滑条，松手后持久化到 NVS                                                               |
| **KDE Connect** | 修改本机名称；发现/配对/解除配对；对已配对在线设备发起「查找」                                 |
| **休眠**        | Light Sleep / Deep Sleep（触摸中断唤醒）；Boost Off（关闭升压后深度睡眠，需插 USB 才能再上电） |
| **电池**        | 实时刷新电压、电量、IP5306 充电/满电/负载状态                                                  |

### KDE Connect（LAN）

- UDP/TCP 身份发现 + mbedTLS 安全会话
- 配对确认对话框（含验证码）
- 支持的插件方向：
  - `kdeconnect.pair`
  - `kdeconnect.mpris` / `kdeconnect.mpris.request`（媒体信息与控制）
  - `kdeconnect.findmyphone.request`（查找本机 → 蜂鸣器）
- 配对设备与证书私钥持久化到 NVS

### 系统

- LVGL 9 触摸 UI，LovyanGFX 驱动 ST7796 屏 + FT5x06 触摸
- 双核分工：Wi-Fi / 事件循环偏 CPU0，LVGL 与 KDE Connect 任务偏 CPU1
- IP5306 电源管理 + ADC 分压测电池

## 硬件

| 项目   | 说明                                                                                  |
| ------ | ------------------------------------------------------------------------------------- |
| 主控   | ESP32-S3（需 PSRAM）                                                                  |
| 显示   | ST7796，320×480，SPI（运行时横屏 480×320）                                            |
| 触摸   | FT5x06，I2C                                                                           |
| 电源   | IP5306 PMIC（I2C，与触摸共用总线）                                                    |
| 电池   | ADC 分压采样（默认 GPIO1）                                                            |
| 蜂鸣器 | LEDC PWM（默认 GPIO15）                                                               |
| 预留   | TF 卡（SPI）、霍尔传感器（ADC）、GNSS（ATGM336H）引脚与部分驱动已定义，主流程暂未接入 |

默认 GPIO 可在 `idf.py menuconfig` → **zx** 中修改，定义见 `main/Kconfig.projbuild`。

## 软件架构

```
app_main
  ├─ display_init()          # LGFX + LVGL 缓冲 / 触摸
  ├─ pmic_init()             # IP5306
  ├─ battery_init()          # 电池 ADC
  ├─ buzzer_init()
  ├─ WifiManager::init()     # CPU0：STA / 扫描 / NVS / SNTP
  ├─ KdeConnectManager::init()
  ├─ ui_create()             # PageManager + ClockPage
  └─ display_start_lvgl_task() + 1ms tick  # CPU1：LVGL + ui_update
```

| 模块        | 路径                             | 职责                            |
| ----------- | -------------------------------- | ------------------------------- |
| 入口        | `main/main.cpp`                  | 初始化顺序                      |
| 显示        | `display.*` / `lgfx.*`           | 屏、触摸、背光、LVGL 任务       |
| 页面栈      | `page_manager.*` / `ui/page.hpp` | push/pop 全屏页面               |
| 时钟页      | `ui/clock_page.*`                | 仪表盘 UI 与周期刷新            |
| 设置页      | `ui/settings_page.*`             | WiFi / 显示 / KDE / 休眠 / 电池 |
| Wi-Fi       | `wifi_manager.*`                 | 扫描连接、凭证、事件跨核回调    |
| KDE Connect | `kdeconnect_manager.*`           | 发现、TLS、配对、媒体、查找     |
| 电源/电池   | `ip5306.*` / `battery.*`         | PMIC 与电量估算                 |
| 蜂鸣器      | `buzzer.*`                       | 查找响铃                        |

## 依赖

- **ESP-IDF** ≥ 6.0（见 `main/idf_component.yml`）
- 目标芯片：`esp32s3`
- 组件管理器拉取：
  - [LovyanGFX](https://github.com/lovyan03/LovyanGFX)
  - [LVGL](https://github.com/lvgl/lvgl) ^9.5
  - [cJSON](https://components.espressif.com/components/espressif/cjson)

可选：仓库内 `.devcontainer` 基于 `espressif/idf` 镜像，可在 Dev Container 中编译。

## 构建与烧录

```bash
# 配置目标（首次）
idf.py set-target esp32s3

# 可选：调整引脚 / KDE 设备名等
idf.py menuconfig   # Component config → zx

# 编译
idf.py build

# 烧录并监视串口（按实际端口修改）
idf.py -p /dev/ttyUSB0 flash monitor
```

分区表见 `partitions.csv`：应用分区约 15.4 MB（`0xF60000`）。`sdkconfig.defaults` 中已打开 KDE Connect 所需的 mbedTLS 证书创建与线程支持。

## 使用说明

1. 上电后进入时钟主界面。
2. 点「设置」→ **WiFi**：打开开关、选择热点并输入密码；连接成功后自动校时。
3. 手机/电脑安装 [KDE Connect](https://kdeconnect.kde.org/)，与设备处于同一局域网。
4. 在对端客户端中发起配对；本机会弹出确认框（含验证码），选择允许/拒绝。
5. 配对后：
   - 主界面媒体卡片可显示并控制对端播放器（对端需支持 MPRIS 插件）
   - 对端「查找设备」会使本机蜂鸣；本机也可在设置中对已配对设备发起查找
6. 休眠：Light/Deep Sleep 后触摸屏幕可唤醒；Boost Off 会切断升压，一般需重新接电。

## 目录结构

```
zx/
├── CMakeLists.txt
├── partitions.csv
├── sdkconfig.defaults
├── main/
│   ├── main.cpp
│   ├── Kconfig.projbuild      # 板级 GPIO / KDE 配置
│   ├── idf_component.yml
│   ├── display.* / lgfx.*
│   ├── ui.cpp / ui.hpp
│   ├── page_manager.*
│   ├── wifi_manager.*
│   ├── kdeconnect_manager.*
│   ├── battery.* / ip5306.* / buzzer.*
│   ├── sd_card.* / hall.*     # 驱动预留
│   └── ui/
│       ├── clock_page.*
│       └── settings_page.*
└── .devcontainer/
```

## 配置项摘要

`menuconfig` → **zx** 常见项：

- LCD / 触摸 / I2C / TF / GNSS / PMU / 蜂鸣器 / 霍尔 / 电池分压电阻
- KDE Connect：默认设备名、TCP 端口（默认 1716）、最大受信任设备数

## 已知限制

- TF 卡、霍尔传感器、GNSS 模块：**引脚与部分驱动已有，尚未接入 UI / 主流程**
- KDE Connect 仅实现部分插件（配对、媒体、查找本机），无完整桌面端功能集
- 并发 TLS 会话受 ESP32-S3 内存限制（内部最多约 2 路连接任务）

## License

本项目采用 [MIT License](LICENSE)。第三方组件（ESP-IDF、LVGL、LovyanGFX 等）遵循其各自许可证。
