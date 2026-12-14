#!/usr/bin/env python3
"""Reproduce and repair a USB shell stranded by inherited LAPIC state in QEMU.

Requires make efi, gdb and the normal UEFI smoke-test dependencies. Both runs
use disk snapshots. A negative control skips apic_prepare_pic_mode; the other
runs the production initialization. The firmware state is changed by actual
CPU instructions, because QEMU's debugger MMIO writes bypass APIC semantics.
"""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile
import time

from test_uefi_boot import QMP, read_serial, wait_for


REPO = Path(__file__).resolve().parent.parent


def gdb_quote(path):
    return json.dumps(str(path))


def run_case(args, skip_repair):
    name = "skipped" if skip_repair else "repaired"
    output = args.output_dir / name
    output.mkdir(parents=True, exist_ok=True)
    serial = output / "serial.log"
    serial.write_bytes(b"")
    with tempfile.TemporaryDirectory(prefix="antigravity-pic-", dir="/tmp") as temporary:
        temporary = Path(temporary)
        qmp_path = temporary / "qmp.sock"
        gdb_path = temporary / "gdb.sock"
        command = [
            "qemu-system-x86_64", "-machine", "q35,i8042=off", "-accel", "tcg",
            "-global", "q35-pcihost.pci-hole64-size=0",
            "-fw_cfg", "name=opt/ovmf/X-PciMmio64Mb,string=0",
            "-m", "256", "-vga", "std", "-display", "none", "-no-reboot",
            "-drive", f"if=pflash,format=raw,readonly=on,file={args.ovmf_code}",
            "-drive", f"if=pflash,format=raw,snapshot=on,file={args.ovmf_vars}",
            "-drive", f"if=none,id=bootdisk,format=raw,snapshot=on,file={args.image}",
            "-device", "qemu-xhci,id=xhci",
            "-device", "usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1",
            "-device", "usb-kbd,bus=xhci.0,id=keyboard",
            "-serial", f"file:{serial}", "-monitor", "none",
            "-qmp", f"unix:{qmp_path},server=on,wait=off",
            "-gdb", f"unix:{gdb_path},server=on,wait=off", "-S",
            "-d", "guest_errors", "-D", str(output / "qemu.log"),
        ]
        (output / "command.json").write_text(json.dumps(command, indent=2) + "\n")
        # At _start paging is off. Execute two MOVs from temporary low RAM,
        # then restore both the original scratch bytes and instruction pointer.
        # No GPR or flags are changed by these instructions.
        code = bytes.fromhex("c7055003e0fe00070100c7058000e0fef0000000")
        backup = temporary / "scratch.bin"
        gdb_commands = [
            "set pagination off", f"file {gdb_quote(args.kernel)}",
            "set architecture i386:x86-64", f"target remote {gdb_path}",
            "hbreak *_start", "continue", "delete breakpoints",
            "set $saved_pc = $pc",
            f"dump binary memory {backup} 0x70000 0x70014",
            f"set {{unsigned char[{len(code)}]}}0x70000 = {{" +
            ",".join(str(byte) for byte in code) + "}",
            "hbreak *0x70014", "set $pc = 0x70000", "continue",
            "delete breakpoints", "set $pc = $saved_pc",
            f"restore {backup} binary 0x70000", "monitor info lapic",
        ]
        if skip_repair:
            gdb_commands += [
                "hbreak *apic_prepare_pic_mode", "continue", "delete breakpoints",
                "set $saved_return = *(unsigned int*)$rsp",
                "set $rsp = $rsp + 4", "set $pc = $saved_return",
            ]
        gdb_commands += ["detach", "quit"]
        injection = output / "inject.gdb"
        injection.write_text("\n".join(gdb_commands) + "\n")
        qmp = None
        with (output / "qemu-output.log").open("wb") as diagnostics:
            process = subprocess.Popen(command, stdout=diagnostics, stderr=subprocess.STDOUT)
            try:
                qmp = QMP(qmp_path, process, time.monotonic() + args.timeout)
                debugger = subprocess.run(["gdb", "-q", "-batch", "-x", str(injection)],
                                          capture_output=True, text=True, timeout=args.timeout)
                debugger_log = debugger.stdout + debugger.stderr
                (output / "gdb.log").write_text(debugger_log)
                if debugger.returncode or "LVT0\t 0x00010700" not in debugger_log or "TPR 0xf0" not in debugger_log:
                    raise RuntimeError("failed to inject masked LINT0 and high TPR; see gdb.log")
                wait_for(process, serial, lambda text: "$ " in text, args.timeout, "shell")
                offset = len(read_serial(serial))
                qmp.type_command("echo irq-handoff-ok")
                if skip_repair:
                    time.sleep(2)
                    if read_serial(serial)[offset:]:
                        raise RuntimeError("negative control unexpectedly processed USB input")
                else:
                    wait_for(process, serial,
                             lambda text: re.search(r"\r?\nirq-handoff-ok\r?\n\$ ", text[offset:]),
                             10, "USB input after PIC delivery repair")
                    state = qmp.call("human-monitor-command", {"command-line": "info lapic"})
                    (output / "lapic-after.txt").write_text(state)
                    if "LVT0\t 0x00000700" not in state or "TPR 0x00" not in state:
                        raise RuntimeError("kernel did not normalize LINT0 and TPR")
                (output / "result.json").write_text(json.dumps({
                    "passed": True, "repair_skipped": skip_repair,
                    "input_processed": not skip_repair,
                }, indent=2) + "\n")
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
    print(f"PASS: {name}: masked firmware LINT0/high TPR; " +
          ("USB input stalls without repair" if skip_repair else "USB shell works after repair"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", type=Path, default=REPO / "antigravity-efi.img")
    parser.add_argument("--kernel", type=Path, default=REPO / "build/my_kernel.bin")
    parser.add_argument("--ovmf-code", type=Path, default=REPO / "ovmf/OVMF_CODE.4m.fd")
    parser.add_argument("--ovmf-vars", type=Path, default=REPO / "ovmf/OVMF_VARS.4m.fd")
    parser.add_argument("--output-dir", type=Path, default=REPO / "build/pic-handoff")
    parser.add_argument("--timeout", type=float, default=60)
    args = parser.parse_args()
    for name in ("image", "kernel", "ovmf_code", "ovmf_vars"):
        path = getattr(args, name).resolve()
        if not path.is_file():
            parser.error(f"missing input file: {path}; run make efi first")
        setattr(args, name, path)
    args.output_dir = args.output_dir.resolve()
    try:
        run_case(args, True)
        run_case(args, False)
    except (OSError, RuntimeError, subprocess.TimeoutExpired) as error:
        parser.exit(1, f"FAIL: {error}; see {args.output_dir}\n")


if __name__ == "__main__":
    main()
