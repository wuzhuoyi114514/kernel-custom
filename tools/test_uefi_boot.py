#!/usr/bin/env python3
"""Test UEFI USB boot/rootfs and optional USB HID input, ring wrap and hotplug."""

import argparse
import json
from pathlib import Path
import re
import socket
import subprocess
import tempfile
import time


REPO = Path(__file__).resolve().parent.parent
BOOT_MARKERS = (
    "[boot] kmain entry",
    "[disk] boot module sectors=",
    "[mount] mounted ext2 on /",
    "[task] created pid=0x00000001",
)
FAULT_MARKERS = ("page fault", "kernel exception", "fatal:")


class QMP:
    def __init__(self, path, process, deadline):
        self.socket = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        while True:
            try:
                self.socket.connect(str(path))
                break
            except (FileNotFoundError, ConnectionRefusedError):
                if process.poll() is not None or time.monotonic() >= deadline:
                    self.socket.close()
                    raise RuntimeError("QEMU did not open its QMP socket")
                time.sleep(0.1)
        self.socket.settimeout(5)
        self.stream = self.socket.makefile("rb")
        greeting = json.loads(self.stream.readline())
        if "QMP" not in greeting:
            raise RuntimeError(f"invalid QMP greeting: {greeting}")
        self.sequence = 0
        self.events = []
        self.call("qmp_capabilities")

    def call(self, command, arguments=None):
        self.sequence += 1
        request = {"execute": command, "id": self.sequence}
        if arguments is not None:
            request["arguments"] = arguments
        self.socket.sendall((json.dumps(request) + "\n").encode())
        while True:
            line = self.stream.readline()
            if not line:
                raise RuntimeError("QEMU closed its QMP connection")
            reply = json.loads(line)
            if "event" in reply:
                self.events.append(reply)
            if reply.get("id") != self.sequence:
                continue  # Asynchronous reset/stop events.
            if "error" in reply:
                raise RuntimeError(f"QMP {command}: {reply['error']}")
            return reply["return"]

    def wait_event(self, name, predicate=lambda data: True, timeout=5):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            for index, event in enumerate(self.events):
                if event["event"] == name and predicate(event.get("data", {})):
                    return self.events.pop(index)
            self.call("query-status")
            time.sleep(0.05)
        raise RuntimeError(f"timed out waiting for QMP event {name}")

    def send_key(self, *keys):
        self.call("send-key", {
            "keys": [{"type": "qcode", "data": key} for key in keys],
            "hold-time": 40,
        })

    def mouse(self, dx=0, dy=0, button=None, down=False):
        events = []
        if dx:
            events.append({"type": "rel", "data": {"axis": "x", "value": dx}})
        if dy:
            events.append({"type": "rel", "data": {"axis": "y", "value": dy}})
        if button is not None:
            events.append({"type": "btn", "data": {"button": button, "down": down}})
        self.call("input-send-event", {"events": events})

    def type_command(self, command):
        special = {" ": ["spc"], ".": ["dot"], "-": ["minus"],
                   "/": ["slash"], ">": ["shift", "dot"], "\n": ["ret"],
                   ";": ["semicolon"], "$": ["shift", "4"], "?": ["shift", "slash"], "\t": ["tab"]}
        for char in command + "\n":
            self.send_key(*special.get(char, [char]))
            time.sleep(0.09)

    def close(self):
        self.stream.close()
        self.socket.close()


def read_serial(path):
    return path.read_text(errors="replace") if path.exists() else ""


def task_returned_to_shell(text):
    exit_marker = text.rfind("[task] exit pid=")
    return exit_marker >= 0 and "$ " in text[exit_marker:]


def wait_for(process, serial, predicate, timeout, description):
    deadline = time.monotonic() + timeout
    while True:
        text = read_serial(serial)
        lowered = text.lower()
        if any(marker in lowered for marker in FAULT_MARKERS):
            raise RuntimeError(f"kernel fault while waiting for {description}")
        if predicate(text):
            return text
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited ({process.returncode}) before {description}")
        if time.monotonic() >= deadline:
            raise RuntimeError(f"timed out waiting for {description}")
        time.sleep(0.1)


MOUSE_RECORD = re.compile(r"MOUSE dx=(-?\d+) dy=(-?\d+) buttons=(\d+) wheel=(-?\d+)")


def mouse_records(text):
    return [tuple(map(int, match)) for match in MOUSE_RECORD.findall(text)]


def test_text_cursor(qmp, process, serial, output, prompt_row=2):
    """Check the visible GOP caret while the shell waits, types and erases."""
    path = output / "cursor.ppm"

    def screenshot():
        # The serial prompt is written before the shell enters its input wait.
        time.sleep(0.15)
        qmp.call("screendump", {"filename": str(path)})
        header, dimensions, maximum, pixels = path.read_bytes().split(b"\n", 3)
        if header != b"P6" or maximum != b"255":
            raise RuntimeError("unexpected QEMU screenshot format")
        width, height = map(int, dimensions.split())
        if len(pixels) != width * height * 3:
            raise RuntimeError("truncated QEMU screenshot")
        return width, height, pixels

    def expect_caret(screen, column):
        width, height, pixels = screen
        x, y = column * 8, (prompt_row + 1) * 8 - 2
        if x + 8 > width or y + 2 > height:
            raise RuntimeError("framebuffer too small for shell cursor check")
        for row in range(y, y + 2):
            offset = (row * width + x) * 3
            if pixels[offset:offset + 8 * 3] != b"\xff" * (8 * 3):
                raise RuntimeError("shell input caret is missing or at the wrong position")

    initial = screenshot()
    expect_caret(initial, 2)
    start = len(read_serial(serial))
    qmp.send_key("a")
    wait_for(process, serial, lambda text: "a" in text[start:], 5, "cursor typing")
    expect_caret(screenshot(), 3)
    qmp.send_key("backspace")
    restored = screenshot()
    expect_caret(restored, 2)
    if restored != initial:
        raise RuntimeError("typing and deleting left framebuffer cursor artifacts")
    print("PASS: visible shell caret, movement and pixel restoration")


def test_usb_input(qmp, process, serial, timeout, hub_depth=0):
    """Verify input in the guest, including DMA ring wrap and slot reclamation."""
    start = len(read_serial(serial))
    qmp.type_command("usbinput.elf")
    wait_for(process, serial, lambda text: "USBINPUT READY" in text[start:],
             timeout, "USB input probe")

    # Check the actual class Output transfer, as well as lock-key translation.
    # A lock LED remains off until the OS sends SET_REPORT(Output).
    if "keyboard LEDs=0x00000001" not in read_serial(serial):
        raise RuntimeError("USB keyboard initial Num Lock LED was not configured")

    def expect_key(keys, code):
        offset = len(read_serial(serial))
        qmp.send_key(*keys)
        wait_for(process, serial,
                 lambda text: re.search(rf"KEY code={code}\r?\n", text[offset:]),
                 5, f"USB key {keys} produces character {code}")
        time.sleep(0.09)

    def lock(key, leds):
        offset = len(read_serial(serial))
        qmp.send_key(key)
        wait_for(process, serial,
                 lambda text: f"keyboard LEDs=0x{leds:08X}" in text[offset:],
                 5, f"USB {key} LED output {leds}")
        time.sleep(0.09)

    lock("caps_lock", 3)
    expect_key(["a"], 65)
    expect_key(["shift", "a"], 97)
    lock("caps_lock", 1)
    expect_key(["a"], 97)
    lock("num_lock", 0)
    expect_key(["kp_8"], 17)                         # Up in navigation mode.
    lock("num_lock", 1)
    expect_key(["kp_8"], 56)
    expect_key(["kp_enter"], 10)
    expect_key(["kp_divide"], 47)

    # Repeat must continue while the interrupt endpoint NAKs unchanged reports.
    offset = len(read_serial(serial))
    qmp.call("input-send-event", {"events": [{"type": "key", "data": {
        "down": True, "key": {"type": "qcode", "data": "c"}}}]})
    try:
        wait_for(process, serial,
                 lambda text: len(re.findall(r"KEY code=99\r?\n", text[offset:])) >= 3,
                 3, "held USB key repeats while the endpoint NAKs")
    finally:
        qmp.call("input-send-event", {"events": [{"type": "key", "data": {
            "down": False, "key": {"type": "qcode", "data": "c"}}}]})
    time.sleep(0.15)
    count = read_serial(serial).count("KEY code=99")
    time.sleep(0.15)
    if read_serial(serial).count("KEY code=99") != count:
        raise RuntimeError("USB key continued repeating after release")

    def flush(key="a"):
        offset = len(read_serial(serial))
        qmp.send_key(key)
        result = wait_for(process, serial,
                          lambda text: "USBINPUT IDLE" in text[offset:],
                          10, "keyboard input and guest mouse queue drain")
        if f"KEY code={ord(key)}\r\n" not in result[offset:] and \
                f"KEY code={ord(key)}\n" not in result[offset:]:
            raise RuntimeError(f"unexpected keyboard report after sending {key}")
        time.sleep(0.06)  # Release the key before another send-key command.
        return result[offset:]

    qmp.mouse(17, -9, "left", True)
    time.sleep(0.1)
    qmp.mouse(button="left", down=False)
    time.sleep(0.1)
    records = mouse_records(flush())
    if sum(ev[0] for ev in records) != 17 or sum(ev[1] for ev in records) != -9:
        raise RuntimeError(f"USB mouse movement was lost or had wrong sign: {records}")
    if not any(ev[2] == 1 for ev in records) or not records or records[-1][2] != 0:
        raise RuntimeError(f"USB mouse press/release was lost: {records}")

    for button, mask in (("right", 2), ("middle", 4)):
        qmp.mouse(button=button, down=True)
        time.sleep(0.1)
        qmp.mouse(button=button, down=False)
        time.sleep(0.1)
        records = mouse_records(flush())
        if not any(ev[2] == mask for ev in records) or not records or records[-1][2] != 0:
            raise RuntimeError(f"USB mouse {button} press/release was lost: {records}")

    qmp.mouse(button="wheel-up", down=True)
    qmp.mouse(button="wheel-up", down=False)
    time.sleep(0.1)
    records = mouse_records(flush())
    if not any(ev[3] != 0 for ev in records):
        raise RuntimeError(f"USB mouse wheel event was lost: {records}")

    # Each batch stays below the guest queue capacity, but the complete run
    # crosses the 255 usable TRBs in both the transfer and event rings.
    stress = []
    for batch in range(20):
        for index in range(16):
            qmp.mouse(1, -2, "left", index % 2 == 0)
            time.sleep(0.025)
        stress.extend(mouse_records(flush()))
    if sum(ev[0] for ev in stress) != 320 or sum(ev[1] for ev in stress) != -640:
        raise RuntimeError("USB mouse lost motion while crossing the transfer ring boundary")
    if len([ev for ev in stress if ev[0] or ev[1]]) < 256:
        raise RuntimeError("fewer than 256 guest mouse reports; ring-wrap coverage inconclusive")

    # Disconnect while a button is held. Other input must remain live and the
    # guest must synthesize release rather than leave a stuck button behind.
    qmp.mouse(button="left", down=True)
    time.sleep(0.1)
    if not any(ev[2] == 1 for ev in mouse_records(flush())):
        raise RuntimeError("USB mouse held button missing before disconnect")
    qmp.call("device_del", {"id": "mouse"})
    qmp.wait_event("DEVICE_DELETED", lambda data: data.get("device") == "mouse")
    time.sleep(0.3)
    records = mouse_records(flush())
    if not records or records[-1][2] != 0:
        raise RuntimeError(f"USB mouse disconnect did not release held buttons: {records}")

    # More detach/attach cycles than the controller's configured slot limit
    # catches slots that were abandoned instead of disabled and reclaimed.
    for cycle in range(18):
        offset = len(read_serial(serial))
        mouse = {"driver": "usb-mouse", "bus": "xhci.0", "id": "mouse"}
        if hub_depth:
            mouse["port"] = "2" + ".1" * (hub_depth - 1) + ".2"
        qmp.call("device_add", mouse)
        wait_for(process, serial, lambda text: "mouse ready" in text[offset:],
                 timeout, f"USB mouse hotplug cycle {cycle + 1}")
        qmp.mouse(3, 4)
        time.sleep(0.1)
        records = mouse_records(flush())
        if sum(ev[0] for ev in records) != 3 or sum(ev[1] for ev in records) != 4:
            raise RuntimeError(f"USB mouse failed after hotplug cycle {cycle + 1}: {records}")
        qmp.call("device_del", {"id": "mouse"})
        qmp.wait_event("DEVICE_DELETED", lambda data: data.get("device") == "mouse")
        time.sleep(0.2)
        flush()

    # A modifier held when unplugged must not leak into the replacement device.
    qmp.call("input-send-event", {"events": [{"type": "key", "data": {
        "down": True, "key": {"type": "qcode", "data": "shift"}}}]})
    time.sleep(0.1)
    qmp.call("device_del", {"id": "keyboard"})
    qmp.wait_event("DEVICE_DELETED", lambda data: data.get("device") == "keyboard")
    time.sleep(0.3)
    offset = len(read_serial(serial))
    keyboard = {"driver": "usb-kbd", "bus": "xhci.0", "id": "keyboard"}
    if hub_depth:
        keyboard["port"] = "2" + ".1" * hub_depth
    qmp.call("device_add", keyboard)
    wait_for(process, serial, lambda text: "keyboard ready" in text[offset:],
             timeout, "USB keyboard hotplug")
    wait_for(process, serial,
             lambda text: "keyboard LEDs=0x00000001" in text[offset:],
             timeout, "USB keyboard LED state restored after hotplug")
    flush("b")
    offset = len(read_serial(serial))
    qmp.send_key("q")
    wait_for(process, serial, lambda text: task_returned_to_shell(text[offset:]),
             10, "USB probe clean exit after keyboard hotplug")


def test_linux_elf(qmp, process, serial, timeout):
    def command(line):
        offset = len(read_serial(serial))
        qmp.type_command(line)
        return wait_for(process, serial, lambda text: text[offset:].endswith("$ "),
                        timeout, line)[offset:]

    if "Linux int80 OK" not in read_serial(serial):
        raise RuntimeError("Linux init did not start the native shell")

    def free_pages_kib():
        report = command("cat /proc/meminfo")
        match = re.search(r"MemFree: (\d+) kB", report)
        if not match:
            raise RuntimeError(f"missing free page count in {report!r}")
        return int(match[1])

    before = free_pages_kib()
    if "Linux int80 OK" not in command("lxstart") or not command("echo $?").endswith("\n42\n$ "):
        raise RuntimeError("raw Linux write/exit or native wait status failed")
    marker = "Linux libc OK check Antigravity OS 0.1 i386"
    for program in ("lxhello", "lxpie", "lxdyn"):
        output = command(program + " check")
        status = command("echo $?")
        if marker not in output or not status.endswith("\n0\n$ "):
            raise RuntimeError(f"{program} failed with {status!r}, output {output!r}")
    output = command("lxmissing check")
    if "cannot execute" not in output or not command("echo $?").endswith("\n126\n$ "):
        raise RuntimeError(f"unexpected dynamic executable result {output!r}")
    output = command("lxproc")
    expected_faults = ["0000000B", "00000004"]  # inherited read-only page, then UD2
    if ("Linux process OK" not in output or "Hello, World!" not in output
            or re.findall(r"fatal signal=0x([0-9A-F]+)", output) != expected_faults
            or not command("echo $?").endswith("\n0\n$ ")):
        raise RuntimeError(f"Linux fork/exec regression: {output!r}")
    if marker in command("lxdyn check > /tmp/lxout") or marker not in command("cat /tmp/lxout"):
        raise RuntimeError("Linux stdout redirection or readback failed")
    if "ALL TESTS PASSED" not in command("forktest"):
        raise RuntimeError("native fork/exec regression after Linux programs")
    after = free_pages_kib()
    if after != before:
        raise RuntimeError(f"page pool changed after Linux tasks exited: {before} -> {after} KiB")
    print("PASS: Linux i386 static, static PIE, dynamic PIE, memory, fork/exec and redirection")


def test_user_shell(qmp, process, serial, timeout):
    def command(line):
        offset = len(read_serial(serial))
        qmp.type_command(line)
        return wait_for(process, serial, lambda text: text[offset:].endswith("$ "),
                        timeout, line)[offset:]

    with tempfile.TemporaryDirectory() as directory:
        expected = subprocess.run(["/bin/sh", str(REPO / "tools/sh-cases.sh"), "red", "blue"],
                                  cwd=directory, text=True, capture_output=True, check=True).stdout
    command("cd /tmp")
    command("sh /sh-cases.sh red blue > result")
    actual = command("cat result")
    if not actual.endswith("\n" + expected + "$ "):
        raise RuntimeError(f"shell output mismatch: expected {expected!r}, got {actual!r}")
    if "syntax error" not in command("echo bad > input >") or "\nalpha beta gamma\nlast\n$ " not in command("cat input"):
        raise RuntimeError("syntax error did not preserve original file")
    command("echo ac")
    offset = len(read_serial(serial))
    for key in ("up", "left", "b", "ret"):
        qmp.send_key(key)
        time.sleep(0.09)
    wait_for(process, serial, lambda text: "\nabc\n$ " in text[offset:], timeout, "history editing")
    if "\nalpha beta gamma\nlast\n$ " not in command("cat inp\t"):
        raise RuntimeError("Tab completion failed")
    for line in ("cat", "while true; do true; done"):
        offset = len(read_serial(serial))
        qmp.type_command(line)
        qmp.send_key("ctrl", "c")
        wait_for(process, serial, lambda text: text[offset:].endswith("\n$ "), timeout, f"interrupt {line}")
        time.sleep(0.09)
        if "\n130\n$ " not in command("echo $?"):
            raise RuntimeError(f"wrong interrupt status for {line}")
    command("cd /")


def test_system_info(qmp, process, serial, timeout, ps2=False):
    """Check generated files and tools through the real shell/syscall path."""
    def command(line):
        offset = len(read_serial(serial))
        qmp.type_command(line)
        text = wait_for(process, serial,
                        lambda text: task_returned_to_shell(text[offset:]),
                        timeout, f"system command {line}")[offset:]
        return text

    text = command("proctest")
    if "=== PROCTEST: ALL PASS ===" not in text or " FAIL" in text:
        raise RuntimeError("in-guest procfs regression failed")
    for line, result in (("uname", "Antigravity"), ("uname -m", "i386"),
                         ("uname -r", "0.1"), ("uname -a", "Antigravity 0.1 i386")):
        if not re.search(rf"(?:^|\r?\n){re.escape(result)}\r?\n", command(line)):
            raise RuntimeError(f"incorrect output/argument delivery for {line}")
    text = command("ps")
    if "PID PPID STATE NAME" not in text or "sh.elf" not in text or "ps.elf" not in text:
        raise RuntimeError("ps omitted the running program or its waiting shell")
    text = command("free")
    if "total used free" not in text or "Managed page pool" not in text:
        raise RuntimeError("free omitted memory usage")
    if not re.search(r"(?:^|\r?\n)up \d+\.\d\d seconds\r?\n", command("uptime")):
        raise RuntimeError("uptime did not report elapsed seconds")

    def input_status(expected):
        text = command("input")
        def value(name):
            match = re.search(rf"(?:^|\r?\n){name}: (\d+)\r?\n", text)
            if not match:
                raise RuntimeError(f"missing input status field {name}")
            return int(match[1])
        if value("USBKeyboards") != expected or value("PS2Initialized") != int(ps2):
            raise RuntimeError("input status mixed native USB and PS/2 keyboards")
        source = "PS2Scancodes" if ps2 else "USBScancodes"
        if not value(source):
            raise RuntimeError(f"input source {source} did not record typed commands")

    initial = 0 if ps2 else 1
    input_status(initial)
    offset = len(read_serial(serial))
    qmp.call("device_add", {"driver": "usb-kbd", "bus": "xhci.0", "id": "status-keyboard"})
    wait_for(process, serial, lambda text: "keyboard ready" in text[offset:],
             timeout, "additional keyboard enumeration")
    input_status(initial + 1)
    qmp.call("device_del", {"id": "status-keyboard"})
    qmp.wait_event("DEVICE_DELETED", lambda data: data.get("device") == "status-keyboard")
    time.sleep(0.3)
    input_status(initial)
    print("PASS: procfs reads, snapshots, read-only behavior, tools, argv and live keyboard counts")


def test_acpi_power(qmp, process, serial, timeout):
    offset = len(read_serial(serial))
    qmp.type_command("sh -c reboot")
    wait_for(process, serial, lambda text: "reboot: run from the initial shell" in text[offset:]
             and task_returned_to_shell(text[offset:]), 10, "denial of child power request")

    offset = len(read_serial(serial))
    qmp.call("query-status")
    qmp.events.clear()
    qmp.type_command("reboot")
    qmp.wait_event("RESET", lambda data: data.get("guest"), timeout=10)
    text = wait_for(process, serial,
                    lambda text: all(marker in text[offset:] for marker in BOOT_MARKERS)
                    and text[offset:].endswith("$ "), timeout, "fresh shell after reboot")
    if "[acpi] reboot via RESET_REG" not in text[offset:] or "reboot via chipset" in text[offset:]:
        raise RuntimeError("q35 did not reboot through its FADT reset register")

    qmp.type_command("shutdown")
    qmp.wait_event("SHUTDOWN", lambda data: data.get("reason") == "guest-shutdown", timeout=10)
    status = qmp.call("query-status")
    if status.get("status") != "shutdown" or "[acpi] S5 via PM1" not in read_serial(serial)[len(text):]:
        raise RuntimeError(f"ACPI S5 did not stop the guest: {status}")
    print("PASS: child denied, guest RESET via FADT, fresh shell and guest SHUTDOWN via S5")


def test_wayland(qmp, process, serial, timeout, output, usb_mouse):
    start = len(read_serial(serial))
    qmp.type_command("wltest")
    log = wait_for(process, serial, lambda s: task_returned_to_shell(s[start:]),
                   timeout, "Wayland IPC checks")
    if "wltest passed" not in log[start:]:
        raise RuntimeError("Wayland IPC checks failed")

    def capture(name):
        path = output / f"wayland-{name}.ppm"
        qmp.call("screendump", {"filename": str(path)})
        header, dimensions, maximum, data = path.read_bytes().split(b"\n", 3)
        w, h = map(int, dimensions.split())
        if header != b"P6" or maximum != b"255" or len(data) != 3*w*h:
            raise RuntimeError("bad Wayland screenshot")
        return w, h, data

    for attempt in range(2):
        start = len(read_serial(serial))
        qmp.type_command("compositor")
        wait_for(process, serial, lambda s: "wayland: listening" in s[start:], timeout, "Wayland listener")
        deadline = time.monotonic() + 10
        while True:
            time.sleep(0.15)
            w, h, first = capture(f"start-{attempt}")
            if (first.count(bytes.fromhex("101b30")) > 10000 and
                    first.count(bytes.fromhex("ffdfd3")) > 100 and
                    first.count(bytes.fromhex("54e3c5")) > 300 and
                    first.count(bytes.fromhex("24294e")) > 1000):
                break
            if time.monotonic() > deadline:
                raise RuntimeError("missing client pixels")
        time.sleep(0.25)
        following = capture("next")[2]
        if sum(a != b for a, b in zip(first, following)) < 1000:
            raise RuntimeError("Wayland client stopped painting")
        qmp.send_key("tab")
        time.sleep(0.3)
        second = capture("focus")[2]
        def pixel(image, x, y):
            at = 3 * ((h//2 + y)*w + w//2 + x)
            return image[at:at+3]
        if pixel(first, -280, -162+8) == pixel(second, -280, -162+8):
            raise RuntimeError("Tab failed to change Wayland window focus")
        qmp.send_key("right")
        time.sleep(0.3)
        moved = capture("moved")[2]
        if all(pixel(second, x+5, y+6) == pixel(moved, x+5, y+6)
               for x, y in ((-280, -162), (-40, -66))):
            raise RuntimeError("focused window did not move")
        if usb_mouse:
            # The right-hand title bar is exposed even when the left window is raised.
            qmp.mouse(100, -116)
            time.sleep(0.1)
            qmp.mouse(0, -116)
            time.sleep(0.1)
            qmp.mouse(button="left", down=True)
            time.sleep(0.1)
            qmp.mouse(0, 64)
            time.sleep(0.1)
            qmp.mouse(button="left", down=False)
            time.sleep(0.3)
            dragged = capture("drag")[2]
            if pixel(dragged, 170, 6) != bytes.fromhex("253853"):
                raise RuntimeError("USB title bar drag did not raise and move the window")
        qmp.send_key("q")
        wait_for(process, serial, lambda s: "wayland: session closed" in s[start:]
                 and task_returned_to_shell(s[start:]), timeout, "clean Wayland shutdown")
    print("PASS: local sockets, shared page lifetime, two Wayland clients, frame updates, "
          "focus, movement, quit and restart")


def test_network(qmp, process, serial, timeout):
    def command(line, marker, serve=None):
        start = len(read_serial(serial))
        qmp.type_command(line)
        if serve:
            serve()
        result = wait_for(process, serial, lambda s: s[start:].endswith("$ "), timeout, line)[start:]
        if marker not in result:
            raise RuntimeError(f"{line!r} expected {marker!r}, got {result!r}")
        return result

    command("net ping 127.0.0.1", "Reply from 127.0.0.1")
    status = command("net", "IPv4: 10.0.2.15")
    for field in ("eth0: e1000 up", "Gateway: 10.0.2.2", "DNS: 10.0.2.3"):
        if field not in status:
            raise RuntimeError(f"missing {field!r} in {status!r}")
    command("net ping 10.0.2.2", "Reply from 10.0.2.2")

    # Only the QEMU virtual router and temporary localhost services are used.
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as udp:
        udp.bind(("127.0.0.1", 0))
        udp.settimeout(6)

        def dns():
            query, peer = udp.recvfrom(512)
            if query[12:] != b"\x04demo\x04test\0\0\1\0\1":
                raise RuntimeError(f"unexpected DNS query {query!r}")
            header = query[:2] + bytes.fromhex("8180 0001 0001 0000 0000")
            answer = bytes.fromhex("c00c 0001 0001 0000003c 0004 c0000207")
            udp.sendto(header + query[12:] + answer, peer)

        command(f"net dns demo.test 10.0.2.2 {udp.getsockname()[1]}", "192.0.2.7", dns)

    with socket.socket() as tcp:
        tcp.bind(("127.0.0.1", 0))
        tcp.listen(1)
        tcp.settimeout(6)

        def http():
            conn, _ = tcp.accept()
            with conn:
                conn.settimeout(5)
                request = b""
                while b"\r\n\r\n" not in request:
                    data = conn.recv(1024)
                    if not data or len(request) > 2048:
                        raise RuntimeError(f"invalid HTTP request {request!r}")
                    request += data
                if not request.startswith(b"GET / HTTP/1.0\r\nHost: 10.0.2.2"):
                    raise RuntimeError(f"unexpected HTTP request {request!r}")
                conn.sendall(b"HTTP/1.0 200 OK\r\nConnection: close\r\n\r\nAntigravity TCP OK\n")

        command(f"net http 10.0.2.2 {tcp.getsockname()[1]}", "Antigravity TCP OK", http)
    command("lxnet", "Linux sockets OK")
    qmp.call("set_link", {"name": "eth0", "up": False})
    command("net", "e1000 link down")
    command("net ping 10.0.2.2", "errno=100")
    command("net ping 127.0.0.1", "Reply from 127.0.0.1")
    qmp.call("set_link", {"name": "eth0", "up": True})
    command("net ping 10.0.2.2", "Reply from 10.0.2.2")
    print("PASS: E1000, DHCP, ARP, ICMP, DNS/UDP, HTTP/TCP, Linux sockets and link recovery")


def test_boot(args, memory):
    keyboard = "ps2" if args.ps2 else "usb"
    if args.usb_hub:
        keyboard += f"-hub{args.usb_hub_depth}"
    output = args.output_dir / f"q35-{keyboard}-{memory}m"
    output.mkdir(parents=True, exist_ok=True)
    serial = output / "serial.log"
    qemu_log = output / "qemu.log"
    console_log = output / "qemu-output.log"
    serial.write_bytes(b"")  # Never accept markers retained by an earlier run.
    with tempfile.TemporaryDirectory(prefix="antigravity-qmp-") as temporary:
        qmp_path = Path(temporary) / "qmp.sock"
        command = [
            "qemu-system-x86_64", "-machine", "q35" if args.ps2 else "q35,i8042=off",
            "-accel", "tcg",
            "-global", "q35-pcihost.pci-hole64-size=0",
            "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
            "-m", str(memory), "-vga", "std", "-display", "none",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,snapshot=on,file={args.ovmf_vars}",
            "-drive", f"if=none,id=bootdisk,format=raw,snapshot=on,file={args.image}",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1",
            "-serial", f"file:{serial}", "-monitor", "none",
            "-qmp", f"unix:{qmp_path},server=on,wait=off",
            "-d", "guest_errors", "-D", str(qemu_log),
        ]
        command.append("-no-shutdown" if args.acpi else "-no-reboot")
        if args.network:
            command.extend(["-netdev", "user,id=lan,ipv6=off", "-device", "e1000,id=eth0,netdev=lan"])
        if args.usb_hub:
            for depth in range(args.usb_hub_depth):
                port = "2" + ".1" * depth
                command.extend(["-device", f"usb-hub,id=hub{depth},bus=xhci.0,port={port}"])
        if not args.ps2:
            port = ",port=2" + ".1" * args.usb_hub_depth if args.usb_hub else ""
            command.extend(["-device", "usb-kbd,bus=xhci.0,id=keyboard" + port])
        if args.usb_input or (args.wayland and not args.ps2):
            port = ",port=2" + ".1" * (args.usb_hub_depth - 1) + ".2" if args.usb_hub else ""
            command.extend(["-device", "usb-mouse,bus=xhci.0,id=mouse" + port])
        # Retain the exact invocation and all diagnostics for failures.
        (output / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        qmp = None
        with console_log.open("wb") as diagnostics:
            process = subprocess.Popen(command, stdout=diagnostics, stderr=subprocess.STDOUT)
            try:
                qmp = QMP(qmp_path, process, time.monotonic() + args.timeout)
                wait_for(process, serial,
                         lambda text: all(marker in text for marker in BOOT_MARKERS)
                         and "$ " in text,
                         args.timeout, "boot rootfs, first user task and shell prompt")
                topology = qmp.call("human-monitor-command", {"command-line": "info usb"})
                (output / "usb-topology.txt").write_text(topology)
                qmp.call("screendump", {"filename": str(output / "boot.ppm")})
                if not args.boot_only:
                    # The Linux init writes one line after the two input status lines.
                    test_text_cursor(qmp, process, serial, output, 3 if args.linux_elf else 2)
                expected = 0 if args.ps2 else 1
                if f"Native USB keyboards at startup: {expected}" not in read_serial(serial):
                    raise RuntimeError("startup native USB count does not match attached devices")
                if args.user_shell:
                    test_user_shell(qmp, process, serial, args.timeout)
                if args.network:
                    test_network(qmp, process, serial, args.timeout)
                if args.linux_elf:
                    test_linux_elf(qmp, process, serial, args.timeout)
                if args.wayland:
                    test_wayland(qmp, process, serial, args.timeout, output, not args.ps2)
                if args.sysinfo:
                    test_system_info(qmp, process, serial, args.timeout, args.ps2)
                if args.usb_input:
                    test_usb_input(qmp, process, serial, args.timeout,
                                   args.usb_hub_depth if args.usb_hub else 0)
                if not args.boot_only:
                    start = len(read_serial(serial))
                    qmp.type_command("echo boot-ok")
                    wait_for(process, serial,
                             lambda text: re.search(r"(?:^|\r?\n)boot-ok\r?\n\$ ", text[start:]),
                             10, f"{keyboard.upper()} keyboard input and shell echo result")
                    start = len(read_serial(serial))
                    qmp.type_command("hello.elf")
                    wait_for(process, serial,
                             lambda text: "Hello, World!" in text[start:]
                             and task_returned_to_shell(text[start:]),
                             10, "rootfs executable output and clean task exit")
                    start = len(read_serial(serial))
                    qmp.type_command("hello.elf > /tmp/boot-test")
                    written = wait_for(process, serial,
                                       lambda text: task_returned_to_shell(text[start:]),
                                       10, "redirected write to the RAM ext2 rootfs")
                    if "Hello, World!" in written[start:]:
                        raise RuntimeError("redirected executable unexpectedly wrote to the console")
                    start = len(read_serial(serial))
                    qmp.type_command("cat /tmp/boot-test")
                    wait_for(process, serial,
                             lambda text: re.search(r"(?:^|\r?\n)Hello, World!\r?\n", text[start:])
                             and re.search(r"(?:^|\r?\n)\$ ", text[start:]),
                             10, "RAM ext2 readback after the redirected write")
                qmp.call("screendump", {"filename": str(output / "shell.ppm")})
                status = qmp.call("query-status")
                if status.get("status") != "running":
                    raise RuntimeError(f"unexpected final VM status: {status}")
                if args.acpi:
                    test_acpi_power(qmp, process, serial, args.timeout)
                final = wait_for(process, serial, lambda text: True, 1, "final healthy state")
                if final.count("[task] fatal signal=") != (2 if args.linux_elf else 0):
                    raise RuntimeError("unexpected user process exception")
            finally:
                if qmp is not None:
                    try:
                        qmp.call("quit")
                    except (OSError, RuntimeError):
                        pass
                    qmp.close()
                if process.poll() is None:
                    process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
    extra = ", USB mouse/wheel/ring-wrap/hotplug" if args.usb_input else ""
    print(f"PASS: q35 USB boot, {keyboard.upper()} keyboard{extra}, {memory} MiB RAM; artifacts: {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=REPO / "antigravity-efi.img")
    parser.add_argument("--ovmf-code", type=Path, default=REPO / "ovmf/OVMF_CODE.4m.fd")
    parser.add_argument("--ovmf-vars", type=Path, default=REPO / "ovmf/OVMF_VARS.4m.fd")
    parser.add_argument("--output-dir", type=Path, default=REPO / "build/uefi-smoke")
    parser.add_argument("--memory", type=int, nargs="+", default=[256, 4608])
    parser.add_argument("--timeout", type=float, default=45)
    parser.add_argument("--boot-only", action="store_true", help="skip typing shell commands")
    parser.add_argument("--ps2", action="store_true", help="use PS/2 keyboard instead of USB")
    parser.add_argument("--usb-input", action="store_true",
                        help="verify USB keyboard/mouse/wheel, ring wrap and hotplug (requires usbinput.elf)")
    parser.add_argument("--usb-hub", action="store_true",
                        help="attach the tested keyboard and mouse through a USB hub (requires --usb-input)")
    parser.add_argument("--usb-hub-depth", type=int, default=1,
                        help="number of nested USB hubs, from 1 to 5 (default: 1)")
    parser.add_argument("--user-shell", action="store_true", help="compare shell scripts with /bin/sh")
    parser.add_argument("--linux-elf", action="store_true", help="check Linux i386 binaries and native shell interoperability")
    parser.add_argument("--network", action="store_true", help="test an E1000 with local DNS and HTTP peers")
    parser.add_argument("--wayland", action="store_true", help="check Wayland sessions and pixels")
    parser.add_argument("--sysinfo", action="store_true",
                        help="test procfs, system utilities, argv and live keyboard counts")
    parser.add_argument("--acpi", action="store_true",
                        help="test shell ACPI reboot and S5 shutdown")
    args = parser.parse_args()
    if args.usb_input and (args.ps2 or args.boot_only):
        parser.error("--usb-input requires USB input and shell commands")
    if (args.sysinfo or args.user_shell or args.linux_elf or args.acpi or args.wayland or args.network) and args.boot_only:
        parser.error("shell tests require shell commands")
    if args.usb_hub and not args.usb_input:
        parser.error("--usb-hub requires --usb-input")
    if not 1 <= args.usb_hub_depth <= 5:
        parser.error("--usb-hub-depth must be between 1 and 5")
    for name in ("image", "ovmf_code", "ovmf_vars"):
        path = getattr(args, name).resolve()
        if not path.is_file():
            parser.error(f"missing input file: {path}; build with make efi first")
        setattr(args, name, path)
    args.output_dir = args.output_dir.resolve()
    with args.image.open("rb") as file:
        file.seek(512)
        if file.read(8) != b"EFI PART":
            parser.error("the boot image does not contain a GPT header; rebuild with make efi")
    for memory in args.memory:
        try:
            test_boot(args, memory)
        except (OSError, ValueError, RuntimeError) as error:
            parser.exit(1, f"FAIL: {memory} MiB: {error}; see {args.output_dir}\n")


if __name__ == "__main__":
    main()
