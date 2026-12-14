#!/usr/bin/env python3
"""Boot the real kernel shell and verify line editing pixels and caret positions.

The default image starts /sh.elf; this test exits it to exercise the kernel
shell, rather than the user shell's independent editor. All disks use snapshots.
"""

import argparse
import json
from pathlib import Path
import subprocess
import tempfile
import time

from test_console_scroll import load_font, screenshot
from test_uefi_boot import BOOT_MARKERS, QMP, read_serial, wait_for


REPO = Path(__file__).resolve().parent.parent
PROMPT = "Kernel:/> "


def expect_input(screen, font, text, cursor):
    """Check two complete rows, including the colored prompt and blank tail."""
    width, height, pixels = screen
    columns = width // 8
    content = PROMPT + text
    if height < 16 or len(content) >= columns * 2:
        raise RuntimeError("framebuffer too small for kernel shell pixel check")
    caret_row, caret_column = divmod(len(PROMPT) + cursor, columns)
    for row in range(2):
        for y in range(8):
            expected = bytearray(width * 3)
            for column in range(columns):
                index = row * columns + column
                if index >= len(content):
                    continue
                char = content[index]
                color = (b"\x00\xaa\x00" if index < 7 else
                         b"\x00\xff\xff" if index == 7 else b"\xff\xff\xff")
                bits = font[ord(char) - 32][y]
                for x in range(8):
                    if bits & (0x80 >> x):
                        at = (column * 8 + x) * 3
                        expected[at:at + 3] = color
            if row == caret_row and y >= 6:
                at = caret_column * 8 * 3
                expected[at:at + 24] = b"\xff" * 24
            offset = ((row * 8 + y) * width) * 3
            if pixels[offset:offset + width * 3] != expected:
                raise RuntimeError(f"incorrect glyphs, stale tail or caret: input={text!r}, cursor={cursor}")


def exercise(qmp, process, serial, output):
    font = load_font()
    checks = []

    def key(name, count=1):
        for _ in range(count):
            qmp.send_key(name)
            time.sleep(0.09)

    def text(value):
        for char in value:
            key({" ": "spc", ".": "dot", "/": "slash", "-": "minus"}.get(char, char))

    def check(name, value, cursor):
        # Keystroke completion precedes the reader redrawing its software caret.
        time.sleep(0.15)
        screen = screenshot(qmp, output / (name + ".ppm"))
        expect_input(screen, font, value, cursor)
        wait_for(process, serial, lambda _: True, 1, name)
        checks.append(name)
        return screen

    start = len(read_serial(serial))
    qmp.type_command("exit")
    wait_for(process, serial, lambda value: "[task] exit pid=" in value[start:],
             10, "user shell exit into kernel shell")
    time.sleep(0.2)
    qmp.type_command("clear")
    initial = check("empty", "", 0)

    text("abc")
    check("typed", "abc", 3)
    key("backspace")
    check("end-backspace", "ab", 2)
    key("backspace", 2)
    key("backspace")
    restored = check("empty-backspace", "", 0)
    if restored != initial:
        raise RuntimeError("typing and backspacing left framebuffer artifacts")

    text("abcd")
    key("left", 2)
    check("left", "abcd", 2)
    key("backspace")
    check("middle-backspace", "acd", 1)
    text("b")
    check("middle-insert", "abcd", 2)
    key("left", 6)
    key("backspace")
    check("left-bound", "abcd", 0)
    key("right", 6)
    check("right-bound", "abcd", 4)
    key("backspace", 4)
    check("erased", "", 0)

    text("abcdefghijklmnopqrstuvwxyz")
    key("left", 20)
    key("up")
    check("history-shorter", "clear", 5)
    key("down")
    check("history-empty", "", 0)

    text("clear")
    key("left", 3)
    check("enter-before", "clear", 2)
    key("ret")
    check("enter-whole-command", "", 0)

    # Put the caret exactly at the start of the next physical row. Backspace
    # must cross the wrap, erase the previous cell, and preserve the prompt.
    columns = initial[0] // 8
    count = columns - len(PROMPT)
    if not 1 <= count <= 255:
        raise RuntimeError("display width does not permit a wrapped input within the 255-character limit")
    text("a" * count)
    check("wrapped", "a" * count, count)
    key("backspace")
    check("wrapped-backspace", "a" * (count - 1), count - 1)
    key("backspace", count - 1)
    final = check("wrapped-erased", "", 0)
    if final != initial:
        raise RuntimeError("wrapped input deletion left framebuffer artifacts")
    return {"checks": checks, "framebuffer_width": initial[0], "framebuffer_height": initial[1]}


def run_case(args, memory):
    source = "ps2" if args.ps2 else "usb"
    output = args.output_dir / f"q35-{source}-{memory}m"
    output.mkdir(parents=True, exist_ok=True)
    serial = output / "serial.log"
    serial.write_bytes(b"")
    with tempfile.TemporaryDirectory(prefix="antigravity-shell-qmp-") as temporary:
        qmp_path = Path(temporary) / "qmp.sock"
        command = [
            "qemu-system-x86_64", "-machine", "q35" if args.ps2 else "q35,i8042=off",
            "-accel", "tcg", "-global", "q35-pcihost.pci-hole64-size=0",
            "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
            "-m", str(memory), "-vga", "std", "-display", "none", "-no-reboot",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,snapshot=on,file={args.ovmf_vars}",
            "-drive", f"if=none,id=bootdisk,format=raw,snapshot=on,file={args.image}",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1",
            "-serial", f"file:{serial}", "-monitor", "none",
            "-qmp", f"unix:{qmp_path},server=on,wait=off",
            "-d", "guest_errors", "-D", str(output / "qemu.log"),
        ]
        if not args.ps2:
            command.extend(["-device", "usb-kbd,bus=xhci.0,id=keyboard"])
        (output / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        qmp = None
        with (output / "qemu-output.log").open("wb") as diagnostics:
            process = subprocess.Popen(command, stdout=diagnostics, stderr=subprocess.STDOUT)
            try:
                qmp = QMP(qmp_path, process, time.monotonic() + args.timeout)
                wait_for(process, serial,
                         lambda value: all(marker in value for marker in BOOT_MARKERS) and "$ " in value,
                         args.timeout, "UEFI boot into user shell")
                result = exercise(qmp, process, serial, output)
                result.update({"keyboard": source, "memory_mib": memory})
                if qmp.call("query-status").get("status") != "running":
                    raise RuntimeError("VM stopped during kernel shell editing")
                (output / "result.json").write_text(json.dumps(result, indent=2) + "\n")
                print(f"PASS: kernel shell {source.upper()} editing, {len(result['checks'])} exact pixel/caret checks; "
                      f"artifacts: {output}")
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
    parser.add_argument("--output-dir", type=Path, default=REPO / "build/kernel-shell")
    parser.add_argument("--memory", type=int, nargs="+", default=[256])
    parser.add_argument("--timeout", type=float, default=60)
    parser.add_argument("--ps2", action="store_true", help="send input through PS/2 instead of USB")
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
