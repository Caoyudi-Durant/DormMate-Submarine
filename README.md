# DormMate–Submarine

> 一个面向宿舍生活的语音与 App 双端灯光助手：不改造原有电路，由小智 AI 理解自然语言，再驱动 360° 舵机机械按压墙壁开关。

![DormMate–Submarine project poster](docs/images/dormmate-poster.png)

![ESP-IDF](https://img.shields.io/badge/ESP--IDF-5.4.4-E7352C)
![Board](https://img.shields.io/badge/Board-ATK--DNESP32S3-00979D)
![Xiaozhi](https://img.shields.io/badge/Xiaozhi-v2.0.3-27AE60)
![License](https://img.shields.io/badge/License-MIT-blue)

## 项目简介

DormMate–Submarine 源于一个真实的宿舍问题：晚上准备睡觉时，最后关灯的人不仅要离开床铺，还要在关灯后穿过摆放着椅子、拖鞋和行李的黑暗房间。

我们的解决方案是一台安装在原墙壁开关外侧的潜艇造型装置。用户可以直接说“帮我关灯”“十秒后关灯”或“房间太亮了”，也可以在 Blinker App 中点击按钮。ESP32-S3 接收结构化控制指令后，驱动连续旋转舵机完成一次机械按键动作。

整个方案不接入宿舍强电线路，不替换原开关，安装和撤除都更加方便。

![Installed DormMate prototype](docs/images/installed-prototype.png)

## 面向人群

- **宿舍学生**：希望在床上完成开关灯，减少夜间摸黑行走。
- **办公室用户**：适配门禁、门锁释放或其他需要远程按压的实体开关。
- **行动不便者与普通家庭用户**：降低频繁起身按键的负担。
- **AIoT 与创客教育**：展示自然语言、MCP、ESP32、舵机和 3D 打印如何组成完整实体智能体。

## 已实现功能

### 小智 AI 语音控制

- 本地唤醒后通过小智完成 ASR、语言模型理解与语音反馈。
- 通过设备端 MCP 工具执行开灯、关灯、延迟执行、取消任务和查询状态。
- 不依赖固定关键词，可以理解“我要睡觉了”“房间太亮了”等自然表达。
- 语音处理线程与舵机工作线程分离，不会因为舵机等待阻塞对话。

### Blinker App 远程控制

- 手机按钮执行一次开关动作。
- 远程调整舵机运行时间、A/B 方向脉宽和方向反转。
- 通过白名单选择安全 GPIO。
- 参数状态回传到 App。
- 参数可写入 NVS，断电重启后继续使用。
- 点灯认证失败后自动重试，不影响小智网络连接。

### 机械与外观

- 潜艇造型 3D 打印外壳。
- 定制底座固定主板、舵机和墙壁开关。
- 360° 连续旋转舵机模拟人手按压。
- 当前原型针对一种墙壁翘板开关完成验证。

## 系统工作方式

```mermaid
flowchart LR
    A["自然语言"] --> B["小智 ASR + LLM"]
    B --> C["MCP 工具调用"]
    D["Blinker App"] --> E["Blinker MQTT"]
    C --> F["FreeRTOS 指令队列"]
    E --> F
    F --> G["LEDC 50 Hz PWM"]
    G --> H["360° 连续旋转舵机"]
    H --> I["机械按压原墙壁开关"]
```

小智注册的设备端工具：

```text
self.room_light.turn_on
self.room_light.turn_off
self.room_light.cancel_turn_off
self.room_light.get_schedule
```

手机和语音最终进入同一个 FreeRTOS 队列，因此不会由两套控制逻辑同时抢占舵机。

## 硬件清单

| 硬件 | 用途 |
|---|---|
| 正点原子 ATK-DNESP32S3 AI 开发板 | ESP32-S3 控制核心、音频、屏幕与 Wi-Fi |
| 360° 连续旋转微型舵机 | 按压墙壁开关 |
| 独立稳定的 5 V 舵机电源 | 避免舵机启动电流造成 ESP32 复位 |
| 3D 打印潜艇外壳与开关底座 | 固定电路、舵机和原墙壁开关 |
| USB 数据线 | 编译烧录和串口调试 |
| 2.4 GHz Wi-Fi | 连接小智和 Blinker 服务 |

### 当前接线

| 舵机线 | 连接 |
|---|---|
| PWM 信号 | GPIO 5 |
| 电源正极 | 独立 5 V |
| GND | 独立电源 GND，并与 DNESP32S3 GND 共地 |

> 不建议从开发板 3.3 V 引脚直接给舵机供电。舵机启动时的瞬时电流可能造成开发板重启或音频异常。

![Prototype wiring](docs/images/wiring-prototype.png)

## 默认舵机参数

| 参数 | 默认值 |
|---|---:|
| PWM 频率 | 50 Hz |
| 停止脉宽 | 1500 μs |
| A 方向脉宽 | 1300 μs |
| B 方向脉宽 | 1650 μs |
| 单次运行时间 | 500 ms |
| 默认 GPIO | 5 |

每次动作结束后，程序都会让舵机回到停止脉宽，并将下一次方向在 A/B 之间切换。下一方向会保存到 NVS。

## Blinker 参数面板

在 Blinker 控制页面添加以下组件，键名必须完全一致：

| 显示名称建议 | 类型 | 键名 | 模式 |
|---|---|---|---|
| 开关灯 | 按键 | `btn-light` | 普通按键 |
| 转动时间 | 滑块 | `ran-time` | 0–255 |
| A 方向脉宽 | 滑块 | `ran-pulse-a` | 0–255 |
| B 方向脉宽 | 滑块 | `ran-pulse-b` | 0–255 |
| 舵机 GPIO | 滑块 | `ran-gpio` | 0–255 |
| 方向反转 | 按键 | `btn-reverse` | 开关按键 |
| 保存参数 | 按键 | `btn-save` | 普通按键 |
| 恢复默认 | 按键 | `btn-default` | 普通按键 |
| 刷新状态 | 按键 | `btn-status` | 普通按键 |
| 参数状态 | 文字组件 | `tex-status` | 无 |

![Blinker control panel](docs/images/blinker-panel.png)

完整配置与参数换算参见 [Blinker 配置指南](docs/BLINKER_SETUP.md)。

## 快速开始

### 1. 环境

- ESP-IDF 5.4.x，本项目验证版本为 5.4.4
- Python 3
- CMake、Ninja 和 ESP-IDF 工具链
- 可连接网络的 ATK-DNESP32S3

### 2. 配置 Blinker Secret Key

真实密钥不会提交到仓库。复制示例文件：

```bash
cp main/boards/atk-dnesp32s3/blinker_secret.example.h \
   main/boards/atk-dnesp32s3/blinker_secret.h
```

编辑 `blinker_secret.h`：

```cpp
#define BLINKER_AUTH_KEY "YOUR_BLINKER_SECRET_KEY"
```

不要把真实密钥提交到 Git。

### 3. 选择板卡并编译

```bash
idf.py set-target esp32s3
idf.py menuconfig
```

在菜单中选择：

```text
Xiaozhi Assistant
└── Board Type
    └── atk-dnesp32s3
```

然后执行：

```bash
idf.py build
```

### 4. 烧录

先查找串口：

```bash
ls /dev/cu.*
```

编译、烧录并打开串口：

```bash
idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

更完整的步骤参见 [构建与烧录指南](docs/BUILD_AND_FLASH.md)。

## 目录说明

```text
.
├── main/boards/atk-dnesp32s3/
│   ├── atk_dnesp32s3.cc          # 板级初始化与 Blinker 启动
│   ├── config.h                  # 默认 GPIO 和舵机参数
│   ├── servo_light_controller.h  # MCP、队列、PWM、NVS 与参数管理
│   ├── blinker_bridge.cc         # Blinker 鉴权、MQTT 与组件协议
│   ├── blinker_bridge.h
│   └── blinker_secret.example.h  # 可公开的密钥模板
├── docs/
│   ├── images/                   # 项目图片
│   ├── BLINKER_SETUP.md
│   ├── BUILD_AND_FLASH.md
│   └── upstream/                 # 小智上游 README 备份
├── hardware/
│   ├── dormmate-submarine.stl    # 3D 打印模型
│   └── README.md
└── LICENSE
```

## 机械结构

![Exploded view](docs/images/exploded-view.jpg)

![Mechanical blueprint](docs/images/mechanical-blueprint.png)

3D 打印文件位于 [`hardware/dormmate-submarine.stl`](hardware/dormmate-submarine.stl)。

## 当前限制

- 当前没有光照、电流或开关位置传感器，设备只能确认“执行了一次机械动作”，不能验证灯实际是亮还是灭。
- `turn_on` 和 `turn_off` 都会执行一次物理按压；如果有人手动操作开关，软件语义可能与实际灯状态不一致。
- GPIO 5 与本板摄像头数据线复用，因此当前固件停用了摄像头初始化。
- 当前底座针对一种墙壁开关建模，安装到其他开关前需要重新校准或调整结构。
- 小智和 Blinker 功能需要可用的网络及对应服务。

## 后续方向

- 增加光敏传感器或电流检测，形成真正的灯光状态闭环。
- 使用滑轨和弹簧预紧结构适配不同宽度的墙壁开关。
- 增加固件签名与安全 OTA。
- 为 GPIO、供电和舵机机械极限增加更多保护。
- 将大型演示视频发布到 GitHub Release 或视频平台。

## 团队

- **Cao Ningyang**：产品概念、工业设计、机械图纸。
- **Cao Yudi**：语言模型接入、设备控制、移动 App。
- **Gu Jiayu、Dashu、Gu Mingde 与 Shimon 课程师生团队**：建模、打印与项目指导。

## 上游项目与许可证

本项目基于 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) v2.0.3 开发，并保留其 MIT 许可证。上游原始 README 已保存在 [`docs/upstream/`](docs/upstream/)。

Blinker 是本项目使用的 App 与 MQTT 交互平台。DormMate 的 Blinker 适配层使用现有网络抽象直接接入 MQTT，以便与 ESP-IDF 5.4.x 和小智固件共同运行。

本仓库代码按照 [MIT License](LICENSE) 发布。3D 模型与项目图片如需用于商业产品，请先联系项目团队确认授权。
