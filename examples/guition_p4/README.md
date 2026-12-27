# GUITION JC4880P443C_I_W · OpenAI Live

[中文安装、配置与恢复说明](README.zh-CN.md) · [SDK integration guide](../../docs/core.md)

This standalone example targets the **4.3-inch GUITION ESP32-P4 v1.x**
with 16 MiB flash, 32 MiB PSRAM and an ESP32-C6 running ESP-Hosted.
The touch UI and setup prompts are in Chinese. Replies default to Mandarin.
The SDK supplies Live signaling, WebRTC, Opus and transcripts.

| Offline controls | Simulated call |
| --- | --- |
| <img src="docs/offline.png" width="216" alt="Offline tests"> | <img src="docs/simulated-call.png" width="216" alt="Simulated Chinese captions"> |

Both images are desktop LVGL renders with synthetic data.

| Interface | Board configuration |
| --- | --- |
| ST7701S | 480 × 800 RGB565, dual-lane MIPI DSI, reset 5, backlight 23 |
| GT911 and ES8311 | Shared I²C bus on SDA 7 and SCL 8 |
| I²S | MCLK 13, BCLK 12, WS 10, DOUT 9, DIN 48, amplifier 11 |
| Audio callbacks | Signed 16-bit mono at 24 kHz, stereo slots at the codec |
| C6 | SDIO slot 1, clock 18, command 19, data 14–17, reset 54 |

**Hardware status.** The app-only update was verified on a P4 v1.3
running the stock V2.2 bootloader. The Chinese UI stayed visible, GT911
touch triggered the audio test and five local WebRTC peer cycles passed.
Repeated 72,000-sample Opus/I²S tests returned microphone and DAC reference
levels. Audible speaker output remains unconfirmed.

The P4 detected the C6 over SDIO and started Wi-Fi station mode with a
test profile. ESP-Hosted 2.13.0 warns of possible RPC timeouts with the
stock 2.3.0 coprocessor firmware. The C6 firmware was left unchanged.
Joining a real access point, time sync, a Live session and restoring the
stock app have not been verified.

The SDK's SCTP library emits ESP-IDF warnings
about unused read/write lock attributes. Its preparation script selects default
lock attributes. Run the local peer test before a call.

## Build without credentials

Activate ESP-IDF **v5.5.6** with ESP32-P4 tools, Python, CMake, Git and a
native C compiler. Run from the repository root in a POSIX shell.

```sh
export IDF_TARGET=esp32p4
export LIVE_PEER_DEPS_DIR="$HOME/.cache/openai-live-esp32/guition-p4/peer"
python tools/prepare_peer.py "$LIVE_PEER_DEPS_DIR"
idf.py -C examples/guition_p4 build
python -m unittest discover -s tests -p 'test_guition*.py'
```

Source the IDF export script if ESP_IDF_VERSION is unset. It should be 5.5.
The first build downloads the [pinned CJK font](../common/fonts/README.md).
For a cached copy, pass `-DLIVE_CJK_TTF=/path/to/DroidSansFallbackFull.ttf`
before `build`. This example needs CJK glyphs for its controls.

If upgrading from the first P4 build, save the generated
`examples/guition_p4/sdkconfig` outside the project and rebuild with the
new defaults. Check for `CONFIG_ESP_HOSTED_MEMPOOL_PREFER_SPIRAM=y` in the
regenerated file. Hosted allocates its transport buffers before FreeRTOS
can reclaim startup RAM. Older settings can cause an idle-task stack
allocation assertion before the display starts.

## Back up and verify

**Installing replaces the factory desktop.** Use only the matching GUITION
board with stock V2.2, its existing bootloader and the original partition
layout. Other 4.3-inch P4 boards may have different wiring. P4 v3.x chips
require a different build. Use the USB Serial/JTAG port, close other serial
programs, replace PORT with your device and keep the same shell open.

```sh
python -m serial.tools.list_ports
PORT=/dev/ttyACM0
umask 077
BACKUP_DIR="$(mktemp -d "$HOME/guition-backup.XXXXXXXX")"
echo "$BACKUP_DIR"
python -m esptool --chip esp32p4 --port "$PORT" read_flash 0 0x1000000 "$BACKUP_DIR/stock.bin"
python examples/guition_p4/check_layout.py "$BACKUP_DIR/stock.bin"
```

Keep the backup private. The checker reads local files only. It compares the
partition tables, checks both app digests and chip revisions, and checks the
stock build identifier. It cannot authenticate the connected hardware or
verify the remaining data partitions. Stop if any check fails.

## Install just the app

After checking the backup and hardware, update the 7 MiB app partition at
`0x20000`. Leave the partition table, bootloader, NVS, resource partition
and C6 firmware in place.

```sh
idf.py -C examples/guition_p4 -p "$PORT" app-flash
```

- **通信自检** runs five local peer lifecycle checks without contacting the API.
- **音频自检** briefly plays a tone and samples the microphone locally. Compare
  the quiet and tone levels and confirm the speaker is connected.
- Reset after offline diagnostics. The SDK initializes once per boot.

Over USB, send `p4 peer` or `p4 audio` on its own line, then query `p4 diag`.
Poll again after `P4:DIAG_BUSY`. Look for `Peer lifecycle test passed` for
the peer test. A complete audio run reports 72,000 samples and the quiet
and tone levels at 500 Hz. The offline log also shows peak microphone
(`mic`) and digital playback reference (`DAC_ref`) levels. The reference
is internal to the ES8311. Check the speaker at CN1 and listen for the
tone to confirm acoustic output. Compare `mic` in a quiet room and when
speaking near the board. Both the query and peak logging are disabled
after provisioning.

## Start a voice session

Connect a trusted board and computer directly over USB. Before running any
diagnostics, use the ESP-IDF Python environment with pyserial installed.

```sh
python examples/guition_p4/provision.py --port "$PORT"
```

Enter a 2.4 GHz Wi-Fi name, password and Live-enabled API key at the prompts.
The serial connection carries plaintext. Keep other serial readers closed.
The example accepts credentials in RAM for one boot. Repeat setup after a
reset. See [credential handling](../../SECURITY.md).

After Wi-Fi and time synchronization, tap **开始对话** to send audio to the
Live API. API usage may incur charges. Use **静音** to mute and **结束对话**
to close the session. Camera input and Responses delegation are disabled.

## Restore just the app

For the app-only update above, use the original full backup from the same
board. Check PORT and BACKUP_DIR again before writing. The commands extract
the original app partition and leave the rest of flash alone.

```sh
python examples/guition_p4/check_layout.py "$BACKUP_DIR/stock.bin" &&
dd if="$BACKUP_DIR/stock.bin" of="$BACKUP_DIR/stock-app.bin" bs=65536 skip=2 count=112 &&
python -m esptool --chip esp32p4 --port "$PORT" write_flash 0x20000 "$BACKUP_DIR/stock-app.bin"
```
