# 晶彩 4.3 英寸 ESP32-P4 语音助手

[English](README.md) · [返回项目首页](../../README.md)

适配 **GUITION JC4880P443C_I_W**。这个独立应用使用上游的 Live、WebRTC 和 Opus 组件，提供中文触摸界面、实时字幕、麦克风静音、音频和通信自检。设备端处理显示、采集和播放，语音推理需要联网访问 OpenAI Live API。

**写入应用会替换原厂桌面。** 以下步骤针对原厂 V2.2 分区布局，仅更新 P4 的应用区，保留原有引导程序、分区表、资源和 C6 固件。先核对板型，再备份同一台设备。

| 离线模式 | 模拟对话 |
| --- | --- |
| <img src="docs/offline.png" width="216" alt="离线自检界面"> | <img src="docs/simulated-call.png" width="216" alt="模拟的对话字幕"> |

两张图均由 LVGL 在电脑上渲染，使用测试文字和模拟音量。

## 适用硬件

| 部件 | 本示例的配置 |
| --- | --- |
| 主控 | ESP32-P4 v1.x，16 MiB Flash，32 MiB PSRAM |
| 屏幕 | ST7701S，480 × 800，双通道 MIPI DSI，RGB565 |
| 触摸 | GT911，与音频芯片共用 I²C，SDA 7、SCL 8 |
| 音频 | ES8311，24 kHz、16 位单声道，功放使能 GPIO 11 |
| 无线 | ESP32-C6，ESP-Hosted，SDIO 槽 1，4 位，复位 GPIO 54 |

仅有“P4 + C6”或“4.3 英寸”字样不足以确定引脚一致。其他板型和 P4 v3.x 需要重新适配。屏幕参数来自[晶彩板级支持包](../../THIRD_PARTY_NOTICES.md#guition-jc4880p443c_i_w-integration)。

## 编译

安装并激活 ESP-IDF **v5.5.6** 的 ESP32-P4 环境，确保有主机 C 编译器、Git、CMake 和 Python。下列终端命令适用于 macOS 或 Linux，在仓库根目录运行。编译和离线测试无需 API 密钥。

```sh
git clone https://github.com/hereww/openai-live-esp32.git
cd openai-live-esp32
export IDF_TARGET=esp32p4
export LIVE_PEER_DEPS_DIR="$HOME/.cache/openai-live-esp32/guition-p4/peer"
python tools/prepare_peer.py "$LIVE_PEER_DEPS_DIR"
idf.py -C examples/guition_p4 build
```

若报 ESP_IDF_VERSION 为空，请重新激活 ESP-IDF 的 export.sh，并确认环境变量为 5.5。首次编译会下载组件和[中文字体](../common/fonts/README.md)。可在 build 前加 `-DLIVE_CJK_TTF=/path/to/DroidSansFallbackFull.ttf` 指向同一份经过校验的字体。中文界面需要保持 LIVE_CJK 开启。

从首版 P4 固件升级时，请先把自动生成的 `examples/guition_p4/sdkconfig` 移到工程外保存，重新编译，再确认新配置包含 `CONFIG_ESP_HOSTED_MEMPOOL_PREFER_SPIRAM=y`。ESP-Hosted 会在系统回收启动内存前分配通信缓冲区。沿用旧配置可能导致空闲任务无法分配栈，设备在亮屏前反复重启。

## 备份和检查

使用数据线连接板子的 USB Serial/JTAG 口，关闭占用串口的工具。将 PORT 换成本机实际串口，后续命令在同一个终端中执行。备份含设备设置，保存在仓库外，切勿上传。

```sh
python -m serial.tools.list_ports
PORT=/dev/ttyACM0
umask 077
BACKUP_DIR="$(mktemp -d "$HOME/guition-backup.XXXXXXXX")"
echo "$BACKUP_DIR"
python -m esptool --chip esp32p4 --port "$PORT" read_flash 0 0x1000000 "$BACKUP_DIR/stock.bin"
python examples/guition_p4/check_layout.py "$BACKUP_DIR/stock.bin"
```

检查工具只读本地文件，核对备份长度、原厂应用标识、镜像校验值、目标芯片和分区表。它无法识别当前接入的实体设备，也无法验证所有备份分区的完整性。若检查失败或板型不符，请停止写入，核对原厂版本。

## 仅写应用区

确认备份和检查成功后再执行。新应用从 `0x20000` 开始，应用分区容量为 7 MiB。无需擦除整片 Flash。

```sh
idf.py -C examples/guition_p4 -p "$PORT" app-flash
```

1. 检查屏幕能否显示中文，点“通信自检”。它在本地创建和关闭 WebRTC 连接对象，不会建立云端会话。
2. 点“音频自检”，设备播放短音并读取麦克风约 3 秒。确认能听到测试音并观察静音和播音时的麦克风数值。若没有声音，请核对喇叭是否已连接。
3. 离线自检会初始化本次启动的 SDK 实例。进入在线模式前先按复位键，再进行 USB 配置。

也可以通过 USB 串口逐行发送 `p4 peer` 或 `p4 audio`，再用 `p4 diag` 查询结果。
收到 `P4:DIAG_BUSY` 时请等待后再查。通信自检通过会显示 `Peer lifecycle test passed`。
音频自检完整运行会显示 72000 个采样点以及静音和播音时的 500 Hz 电平。
未配置时，串口还会打印 `Offline peaks`。其中 `mic` 是麦克风峰值，`DAC_ref` 是 ES8311 的内部数字播放参考。芯片有播放信号时，仍需确认喇叭已接在 CN1，并实际听到短音。若需排查麦克风，可分别在安静和近距离说话时自检，对比两次的 `mic`。设备接受联网配置后会关闭此查询和峰值输出。

## 联网对话

在可信电脑和设备之间使用直连 USB。串口配置使用明文传输，程序不会把 Wi-Fi 密码或 API 密钥写入本示例的固件或配置文件。请勿在共享终端、串口记录工具或聊天中输入密钥。

```sh
python examples/guition_p4/provision.py --port "$PORT"
```

依次输入 2.4 GHz Wi-Fi 名称、密码和可使用 OpenAI Live 的 API 密钥。重启后须重新输入。等联网和校时完成，点“开始对话”才会向云端发送语音，可能产生 API 费用。点“静音”可暂停传送麦克风声音，点“结束对话”关闭会话。当前示例不启用摄像头。

## 恢复原厂应用

仅适用于上述只更新了 P4 应用分区的情形。使用同一台板子的原始备份；若已换终端，先重新设置 PORT 与 BACKUP_DIR。不要选用其他设备的备份。

```sh
python examples/guition_p4/check_layout.py "$BACKUP_DIR/stock.bin" &&
dd if="$BACKUP_DIR/stock.bin" of="$BACKUP_DIR/stock-app.bin" bs=65536 skip=2 count=112 &&
python -m esptool --chip esp32p4 --port "$PORT" write_flash 0x20000 "$BACKUP_DIR/stock-app.bin"
```

## 验证情况

在原厂 V2.2 分区布局的 P4 v1.3 上只写入应用，校验通过。已确认中文界面持续显示，GT911 点击可触发音频自检，离线 WebRTC 连续完成五次创建及释放。ES8311 每次自检处理 72,000 个采样点，可读到麦克风和 DAC 参考信号。实际扬声器出声仍需确认。

P4 通过 SDIO 识别到 ESP32-C6，测试配置可启动 Wi-Fi 客户端。主机 ESP-Hosted 2.13.0 与板载 C6 固件 2.3.0 存在版本差异，驱动提示可能发生 RPC 超时。保留了 C6 原固件。尚未验证真实热点接入、校时、云端对话或回刷原厂应用。

上游通信库有 ESP-IDF 不支持读写锁属性的链接警告，其移植脚本已改用默认锁属性。
