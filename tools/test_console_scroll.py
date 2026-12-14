#!/usr/bin/env python3
"""Stress real UEFI console scrolling and verify final pixels and keyboard input.

Run make efi with scrolltest in USER_PROGS first. All disks use snapshots.
Elapsed wall time is diagnostic: QEMU host load and renderer performance vary;
the functional assertions do not impose an arbitrary throughput threshold.
"""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time

from test_uefi_boot import BOOT_MARKERS, QMP, read_serial, task_returned_to_shell, wait_for


REPO = Path(__file__).resolve().parent.parent
LINES = 2048
ROW = re.compile(r"^SCROLL ROW (\d{4}) abcdefghijklmnopqrstuvwxyz 0123456789\r?$", re.MULTILINE)


def load_font():
    """Read the existing bitmap asset used by both screen and window text."""
    source = (REPO / "arch/fbcon.c").read_text()
    font = source.split("const uint8_t g_font[95][8] = {", 1)[1].split("\n};", 1)[0]
    glyphs = []
    for group in re.findall(r"\{([^{}]*)\}", font):
        values = [int(value, 16) for value in re.findall(r"0x[0-9a-fA-F]+", group)]
        if len(values) != 8:
            raise RuntimeError("invalid console font asset")
        glyphs.append(values)
    if len(glyphs) != 95:
        raise RuntimeError("console font asset does not contain printable ASCII")
    return glyphs


def screenshot(qmp, path):
    qmp.call("screendump", {"filename": str(path)})
    header, dimensions, maximum, pixels = path.read_bytes().split(b"\n", 3)
    if header != b"P6" or maximum != b"255":
        raise RuntimeError("unexpected QEMU screenshot format")
    width, height = map(int, dimensions.split())
    if len(pixels) != width * height * 3:
        raise RuntimeError("truncated QEMU screenshot")
    return width, height, pixels


def expect_row(screen, font, row, text, caret=None):
    """Check the whole visible row, including blank pixels after the text."""
    width, height, pixels = screen
    if row < 0 or (row + 1) * 8 > height or len(text) * 8 > width:
        raise RuntimeError("framebuffer too small for console pixel assertion")
    for y in range(8):
        expected = bytearray(width * 3)
        for column, char in enumerate(text):
            if not 32 <= ord(char) <= 126:
                raise RuntimeError("test row contains non-printable ASCII")
            bits = font[ord(char) - 32][y]
            for x in range(8):
                if bits & (0x80 >> x):
                    at = (column * 8 + x) * 3
                    expected[at:at + 3] = b"\xff\xff\xff"
        if caret is not None and y >= 6:
            at = caret * 8 * 3
            expected[at:at + 8 * 3] = b"\xff" * (8 * 3)
        offset = ((row * 8 + y) * width) * 3
        if pixels[offset:offset + width * 3] != expected:
            raise RuntimeError(f"incorrect pixels or stale text on console row {row}: {text!r}")


def type_without_enter(qmp, command):
    # Isolate workload time from the deliberately paced command keystrokes.
    special = {".": "dot", "-": "minus", "/": "slash", " ": "spc"}
    for char in command:
        qmp.send_key(special.get(char, char))
        time.sleep(0.09)


def run_case(args, memory):
    output = args.output_dir / f"q35-scroll-{memory}m"
    output.mkdir(parents=True, exist_ok=True)
    serial = output / "serial.log"
    serial.write_bytes(b"")
    with tempfile.TemporaryDirectory(prefix="antigravity-scroll-qmp-") as temporary:
        qmp_path = Path(temporary) / "qmp.sock"
        command = [
            "qemu-system-x86_64", "-machine", "q35,i8042=off", "-accel", "tcg",
            "-global", "q35-pcihost.pci-hole64-size=0",
            "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
            "-m", str(memory), "-vga", "std", "-display", "none", "-no-reboot",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,snapshot=on,file={args.ovmf_vars}",
            "-drive", f"if=none,id=bootdisk,format=raw,snapshot=on,file={args.image}",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1",
            "-device", "usb-kbd,bus=xhci.0,id=keyboard",
            "-serial", f"file:{serial}", "-monitor", "none",
            "-qmp", f"unix:{qmp_path},server=on,wait=off",
            "-d", "guest_errors", "-D", str(output / "qemu.log"),
        ]
        (output / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        qmp = None
        with (output / "qemu-output.log").open("wb") as diagnostics:
            process = subprocess.Popen(command, stdout=diagnostics, stderr=subprocess.STDOUT)
            try:
                qmp = QMP(qmp_path, process, time.monotonic() + args.timeout)
                wait_for(process, serial,
                         lambda text: all(marker in text for marker in BOOT_MARKERS) and "$ " in text,
                         args.timeout, "USB shell")
                start = len(read_serial(serial))
                type_without_enter(qmp, "scrolltest.elf")
                began = time.monotonic()
                qmp.send_key("ret")
                text = wait_for(process, serial,
                                lambda text: ("SCROLL DONE" in text[start:] and
                                              task_returned_to_shell(text[start:])) or
                                "scrolltest.elf: not found" in text[start:] or
                                "SCROLL ERROR" in text[start:],
                                args.timeout, "console scroll workload and return to shell")[start:]
                elapsed = time.monotonic() - began
                if "scrolltest.elf: not found" in text:
                    raise RuntimeError("scrolltest.elf missing from image; add scrolltest to USER_PROGS and rebuild")
                rows = [int(match) for match in ROW.findall(text)]
                if rows != list(range(LINES)):
                    raise RuntimeError(f"serial scroll rows lost, duplicated or reordered: {len(rows)}/{LINES}")
                if "SCROLL ERROR" in text or "SCROLL BEGIN lines=2048 batch=64" not in text:
                    raise RuntimeError("scroll workload reported failure")
                timing = re.search(r"SCROLL TIME centiseconds=(\d+)\r?\n", text)
                if not timing:
                    raise RuntimeError("missing workload PIT timing")
                # The shell prompt arrives just before the input wait draws its caret.
                time.sleep(0.15)
                screen = screenshot(qmp, output / "scroll.ppm")
                font = load_font()
                screen_rows = screen[1] // 8
                for offset, line in ((4, "SCROLL TAIL ONE"), (3, "SCROLL TAIL TWO"),
                                     (2, "SCROLL DONE"), (1, "$ ")):
                    expect_row(screen, font, screen_rows - offset, line, 2 if offset == 1 else None)
                # Make sure scrolling did not leave the software caret in earlier rows,
                # and normal keyboard input still moves and restores the live caret.
                qmp.send_key("a")
                wait_for(process, serial, lambda value: value.endswith("a"),
                         5, "typing after scrolling")
                time.sleep(0.15)
                expect_row(screenshot(qmp, output / "typed.ppm"), font, screen_rows - 1, "$ a", 3)
                qmp.send_key("backspace")
                time.sleep(0.15)
                restored = screenshot(qmp, output / "erased.ppm")
                if restored != screen:
                    raise RuntimeError("post-scroll typing/deleting left cursor artifacts")
                echo_start = len(read_serial(serial))
                qmp.type_command("echo scroll-ok")
                wait_for(process, serial,
                         lambda value: re.search(r"(?:^|\r?\n)scroll-ok\r?\n\$ ", value[echo_start:]),
                         10, "shell command after scrolling")
                screenshot(qmp, output / "shell.ppm")
                result = {
                    "lines": LINES, "batch_lines": 64, "memory_mib": memory,
                    "wall_seconds": round(elapsed, 6),
                    "observed_pit_centiseconds": int(timing[1]),
                    "note": "PIT counts may undercount while syscalls mask interrupts; wall time includes launch and serial drain.",
                    "framebuffer_width": screen[0], "framebuffer_height": screen[1],
                }
                (output / "result.json").write_text(json.dumps(result, indent=2) + "\n")
                status = qmp.call("query-status")
                if status.get("status") != "running":
                    raise RuntimeError(f"unexpected final VM status: {status}")
                print(f"PASS: {LINES} lines, exact tail pixels/caret, serial order and keyboard input; "
                      f"{elapsed:.3f}s wall, {timing[1]} observed PIT cs; artifacts: {output}")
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


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=REPO / "antigravity-efi.img")
    parser.add_argument("--ovmf-code", type=Path, default=REPO / "ovmf/OVMF_CODE.4m.fd")
    parser.add_argument("--ovmf-vars", type=Path, default=REPO / "ovmf/OVMF_VARS.4m.fd")
    parser.add_argument("--output-dir", type=Path, default=REPO / "build/console-scroll")
    parser.add_argument("--memory", type=int, nargs="+", default=[256])
    parser.add_argument("--timeout", type=float, default=120)
    args = parser.parse_args()
    for name in ("image", "ovmf_code", "ovmf_vars"):
        path = getattr(args, name).resolve()
        if not path.is_file():
            parser.error(f"missing input file: {path}; build with make efi first")
        setattr(args, name, path)
    args.output_dir = args.output_dir.resolve()
    for memory in args.memory:
        try:
            run_case(args, memory)
        except (OSError, ValueError, RuntimeError) as error:
            parser.exit(1, f"FAIL: {memory} MiB: {error}; see {args.output_dir}\n")


if __name__ == "__main__":
    main()
