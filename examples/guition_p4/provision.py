#!/usr/bin/env python3
"""Configure one trusted GUITION P4 over a direct USB connection for this boot."""

import argparse
import getpass
import json
import sys
import time
import warnings


class ProvisionError(Exception):
    """Only fixed, safe-to-display messages belong here."""


ERRORS = {
    b"P4:RESET_REQUIRED": "请重启开发板，并在运行本地自检之前配置。",
    b"P4:AUDIO_ERROR": "音频设备未就绪。请检查音频硬件并重启。",
    b"P4:WIFI_ERROR": "Wi-Fi 初始化失败。请检查 C6 和网络配置后重启。",
    b"P4:INIT_FAILED": "设备初始化失败。请重启后重试。",
    b"P4:REJECTED": "设备未接受配置。请检查输入并重启后重试。",
}


def packet(ssid, password, key):
    """Match the firmware's byte limits and the upstream Wi-Fi profile format."""
    if any(ord(c) < 32 or ord(c) == 127 for c in ssid + password):
        raise ProvisionError("Wi-Fi 名称和密码不能包含控制字符。")
    if not 1 <= len(ssid.encode()) <= 32:
        raise ProvisionError("Wi-Fi 名称须为 1–32 个 UTF-8 字节。")
    if password and not 8 <= len(password.encode()) <= 63:
        raise ProvisionError("Wi-Fi 密码须为空或 8–63 个 UTF-8 字节。")
    if not 1 <= len(key) <= 511 or any(not 33 <= ord(c) <= 126 for c in key):
        raise ProvisionError("API 密钥须为 1–511 个可见 ASCII 字符，不含空格。")
    payload = json.dumps(
        dict(ssid=ssid, password=password, key=key),
        ensure_ascii=False,
        separators=(",", ":"),
    )
    return bytearray(f"p4 setup {payload}\n", "utf-8")


def choose_port(ports, requested):
    devices = [
        port.device
        for port in ports
        if (port.vid, port.pid) == (0x303A, 0x1001)
        and (requested is None or port.device == requested)
    ]
    if len(devices) != 1:
        raise ProvisionError("请连接一块乐鑫 USB 调试设备，或用 --port 指定唯一串口。")
    return devices[0]


def prompt():
    if not sys.stdin.isatty():
        raise ProvisionError("请在本机交互式终端中运行。")
    print("仅限自己的开发板和可信 USB 连接。配置以明文发送，重启后需重新输入。")
    with warnings.catch_warnings():
        # getpass would otherwise fall back to an echoed read on some terminals.
        warnings.simplefilter("error", getpass.GetPassWarning)
        return packet(
            input("2.4 GHz Wi-Fi 名称 > "),
            getpass.getpass("Wi-Fi 密码 > "),
            getpass.getpass("OpenAI Live API 密钥 > "),
        )


def send_once(port, data):
    """Poll for a complete ready line. Never replay credentials on timeout/reset."""
    sent = False
    accepted = False
    deadline = time.monotonic() + 18
    poll_at = 0
    pending = bytearray()
    dropping = False
    while time.monotonic() < deadline:
        if time.monotonic() >= poll_at:
            port.write(b"p4 status\n")
            poll_at = time.monotonic() + (1.5 if sent else 0.75)
        chunk = port.readline(256)
        if not chunk:
            continue
        if len(pending) + len(chunk) > 256:
            dropping = True
        if not dropping:
            pending.extend(chunk)
        if not chunk.endswith(b"\n"):
            continue
        line = b"" if dropping else bytes(pending).rstrip(b"\r\n")
        pending.clear()
        dropping = False
        if line in ERRORS:
            raise ProvisionError(ERRORS[line])
        if line == b"P4:WAIT_CONFIG_V1":
            if accepted:
                raise ProvisionError("开发板已重启。请重新运行配置工具。")
            if not sent:
                if port.write(data) != len(data):
                    raise ProvisionError("USB 写入不完整。请重启后重试。")
                sent = True
                poll_at = time.monotonic() + 1.5
                deadline = time.monotonic() + 55
        elif line in (b"P4:CONFIG_ACCEPTED", b"P4:JOINING", b"P4:ONLINE"):
            if not sent:
                raise ProvisionError("开发板已有配置。请重启后再配置。")
            accepted = True
            if line == b"P4:ONLINE":
                return
    if not sent:
        raise ProvisionError("未收到这版固件的就绪标志，未发送配置。")
    raise ProvisionError("尚未确认联网和校时。请检查 2.4 GHz Wi-Fi、密码及网络时间服务。")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", help="例如 /dev/ttyACM0 或 COM3")
    args = parser.parse_args()
    try:
        import serial
        from serial.tools import list_ports
    except ImportError:
        sys.exit("请在 ESP-IDF 的 Python 环境中运行，或安装 pyserial。")

    data = bytearray()
    try:
        device = choose_port(list_ports.comports(), args.port)
        data = prompt()
        port = serial.Serial(None, 115200, timeout=0.2, write_timeout=3, exclusive=True)
        port.port = device
        # Match tools/device_console.py's USB Serial/JTAG no-reset attach.
        port.dtr = port.rts = True
        with port:
            port.rts = False
            port.dtr = False
            port.reset_input_buffer()
            send_once(port, data)
    except ProvisionError as exc:
        sys.exit(str(exc))
    except getpass.GetPassWarning:
        sys.exit("无法关闭终端回显。请换用支持隐藏输入的本机终端。")
    except (serial.SerialException, OSError, ValueError, EOFError, KeyboardInterrupt):
        sys.exit("配置未完成。请检查输入和串口连接，重启开发板后重试。")
    finally:
        data[:] = b"\0" * len(data)
    print("已联网并完成校时。轻触屏幕上的“开始对话”后才会连接 Live API。")


if __name__ == "__main__":
    main()
