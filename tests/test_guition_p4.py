"""USB provisioning tests. No pyserial installation, device or network required."""

import importlib.util
import io
import json
import sys
import unittest
import warnings
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

SPEC = importlib.util.spec_from_file_location(
    "provision", Path(__file__).resolve().parents[1] / "examples/guition_p4/provision.py"
)
assert SPEC and SPEC.loader
provision = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(provision)

READY = b"P4:WAIT_CONFIG_V1\r\n"
ONLINE = b"P4:ONLINE\n"
ACCEPTED = b"P4:CONFIG_ACCEPTED\n"
JOINING = b"P4:JOINING\n"
STATUS = b"p4 status\n"
BOARD = SimpleNamespace(device="fixture", vid=0x303A, pid=0x1001)


class FakePort:
    def __init__(self, *chunks):
        self.chunks = iter(chunks)
        self.writes = []
        self.now = 0
        self.short_write = False

    def write(self, data):
        self.writes.append(bytes(data))
        if self.short_write and data != STATUS:
            return len(data) - 1
        return len(data)

    def readline(self, limit):
        self.now += 0.2
        chunk = next(self.chunks, b"")
        if isinstance(chunk, Exception):
            raise chunk
        assert len(chunk) <= limit
        return chunk

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        pass

    def reset_input_buffer(self):
        pass

    def send(self):
        with patch.object(provision.time, "monotonic", lambda: self.now):
            provision.send_once(self, provision.packet("fixture", "password", "fixture-key"))

    @property
    def setup(self):
        return [data for data in self.writes if data.startswith(b"p4 setup ")]


class ProvisionTest(unittest.TestCase):
    def test_utf8_and_json_escaping(self):
        fields = dict(ssid='测试"\\', password='123456"\\', key="!~" * 255 + "x")
        data = provision.packet(**fields)
        self.assertTrue(data.startswith(b"p4 setup ") and data.endswith(b"\n"))
        self.assertEqual(json.loads(data[9:-1]), fields)
        self.assertLessEqual(len(data), 1536)
        provision.packet("界" * 10 + "AB", "界" * 21, "x")
        provision.packet("open", "", "x")

    def test_invalid_fields(self):
        for ssid, password, key in (
            ("", "", "x"),
            ("界" * 11, "", "x"),
            ("bad\0name", "", "x"),
            ("x", "1234567", "x"),
            ("x", "界" * 21 + "a", "x"),
            ("x", "password\n", "x"),
            ("x", "", ""),
            ("x", "", "x" * 512),
            ("x", "", "a b"),
            ("x", "", "x\x7f"),
            ("x", "", "x\n"),
            ("x", "", "界"),
        ):
            with self.subTest(ssid=ssid, password=password, key=key):
                with self.assertRaises(provision.ProvisionError):
                    provision.packet(ssid, password, key)

    def test_select_exactly_one_espressif_port(self):
        other = SimpleNamespace(device="other", vid=0x303A, pid=0x1001)
        unrelated = SimpleNamespace(device="serial", vid=1, pid=2)
        self.assertEqual(provision.choose_port([BOARD, unrelated], None), "fixture")
        self.assertEqual(provision.choose_port([BOARD, other], "other"), "other")
        for ports, requested in (([], None), ([BOARD, other], None), ([unrelated], "serial")):
            with self.assertRaises(provision.ProvisionError):
                provision.choose_port(ports, requested)

    def test_fragmented_ready_duplicate_prompt_and_missed_online_event(self):
        port = FakePort(b"boot\n", b"P4:WAIT_", b"CONFIG_V1\r\n", READY,
                        ACCEPTED, JOINING, *([b""] * 10), ONLINE)
        port.send()
        self.assertEqual(len(port.setup), 1)
        self.assertIn(STATUS, port.writes[port.writes.index(port.setup[0]) + 1:])

    def test_wait_for_exact_marker(self):
        port = FakePort(b"log " + READY, b"x" * 256, READY, b"P4:WAIT_CONFIG_V1")
        with self.assertRaises(provision.ProvisionError):
            port.send()
        self.assertFalse(port.setup)

    def test_device_errors_and_already_configured_do_not_receive_credentials(self):
        for line in [*provision.ERRORS, ACCEPTED, ONLINE, JOINING]:
            port = FakePort(line.rstrip() + b"\n")
            with self.assertRaises(provision.ProvisionError):
                port.send()
            self.assertFalse(port.setup)
            self.assertLess(port.now, 1)

    def test_timeout_reboot_and_errors_never_replay_setup(self):
        for line in [*provision.ERRORS, READY, b""]:
            port = FakePort(READY, ACCEPTED, line.rstrip() + b"\n")
            with self.assertRaises(provision.ProvisionError):
                port.send()
            self.assertEqual(len(port.setup), 1)
            if line:
                self.assertLess(port.now, 1)
            else:
                self.assertGreaterEqual(port.now, 55)

    def test_incomplete_write_is_fatal(self):
        port = FakePort(READY, ONLINE)
        port.short_write = True
        with self.assertRaises(provision.ProvisionError):
            port.send()
        self.assertEqual(len(port.setup), 1)

    def test_getpass_never_falls_back_to_terminal_echo(self):
        def fallback(prompt):
            warnings.warn("test fallback", provision.getpass.GetPassWarning)
            self.fail("fallback must stop before reading echoed input")

        with patch.object(sys.stdin, "isatty", return_value=True), \
             patch("builtins.input", return_value="fixture"), \
             patch.object(provision.getpass, "getpass", fallback), \
             patch("builtins.print"), self.assertRaises(provision.getpass.GetPassWarning):
            provision.prompt()

    def test_serial_disconnect_does_not_disclose_raw_logs_or_errors(self):
        port = FakePort(READY, b"private-log\n", OSError("fixture-key"))
        serial = SimpleNamespace(Serial=lambda *a, **kw: port, SerialException=OSError)
        tools = SimpleNamespace(list_ports=SimpleNamespace(comports=lambda: [BOARD]))
        data = provision.packet("fixture", "password", "fixture-key")
        output = io.StringIO()
        with patch.dict(sys.modules, {"serial": serial, "serial.tools": tools}), \
             patch.object(sys, "argv", ["provision.py", "--port", "fixture"]), \
             patch.object(sys, "stdout", output), patch.object(sys, "stderr", output), \
             patch.object(provision, "prompt", return_value=data), \
             self.assertRaises(SystemExit) as error:
            provision.main()
        self.assertEqual(len(port.setup), 1)
        self.assertFalse(any(data))
        for secret in ("password", "fixture-key", "private-log"):
            self.assertNotIn(secret, output.getvalue() + str(error.exception))
