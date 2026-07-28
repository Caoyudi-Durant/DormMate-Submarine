# 构建与烧录

## 环境要求

- ESP-IDF 5.4.x，验证版本为 5.4.4
- ESP32-S3 工具链
- CMake 与 Ninja
- USB 数据线

## 配置密钥

```bash
cp main/boards/atk-dnesp32s3/blinker_secret.example.h \
   main/boards/atk-dnesp32s3/blinker_secret.h
```

将本地文件中的占位内容替换为 Blinker Secret Key。该文件已被 `.gitignore` 排除。

## 激活 ESP-IDF

根据本机安装位置运行：

```bash
source /path/to/esp-idf/export.sh
```

## 选择目标与板卡

```bash
idf.py set-target esp32s3
idf.py menuconfig
```

选择 `Xiaozhi Assistant -> Board Type -> atk-dnesp32s3`。

## 编译

```bash
idf.py build
```

## 查找串口

macOS：

```bash
ls /dev/cu.*
```

Linux：

```bash
ls /dev/ttyUSB* /dev/ttyACM*
```

## 烧录与监视

```bash
idf.py -p /dev/cu.usbmodemXXXX flash monitor
```

只更新应用分区：

```bash
idf.py -p /dev/cu.usbmodemXXXX app-flash
```

## 正常启动日志

应看到类似：

```text
MCP: Add tool: self.room_light.turn_on
MCP: Add tool: self.room_light.turn_off
servo_light: Continuous servo ready on GPIO 5
blinker: Blinker authentication succeeded
blinker: Blinker MQTT connected
MQTT: Connected to endpoint
Application: STATE: idle
```

## 常见问题

### 舵机动作时开发板重启

使用独立稳定的 5 V 电源为舵机供电，并确保舵机电源 GND 与开发板 GND 共地。

### 小智答应了，但舵机不动

检查串口中是否注册了 `self.room_light.*` 工具，并确认烧录的是本仓库生成的新固件。

### Blinker 显示离线

检查 Wi-Fi、Secret Key 和串口中的 Blinker 鉴权日志。固件会在失败后每 10 秒自动重试。

### App 有消息但舵机不动

确认组件键名没有空格，尤其是 `btn-light`。

### GPIO 修改后舵机不动

GPIO 只有点击“保存参数”后才正式切换；还必须把舵机信号线实际移动到同一引脚。
