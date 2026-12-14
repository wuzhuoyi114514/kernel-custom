#!/usr/bin/env python3
"""Run the production xHCI initialization against a host MMIO model."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile


REPO = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc", help="host C compiler (default: cc)")
    parser.add_argument("--no-sanitize", action="store_true",
                        help="omit address/undefined sanitizers")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="antigravity-xhci-") as directory:
        temporary = Path(directory)
        # Use the system libc headers; the kernel's freestanding stdint.h and
        # string.h must not shadow host/sanitizer declarations.
        for header in ("usb_hid.h", "usb.h", "keyboard.h", "mouse.h", "pci.h", "memory.h", "io.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        (temporary / "debug.h").write_text(
            "#define dbg_info(s,m) ((void)0)\n"
            "#define dbg_warn(s,m) ((void)0)\n"
            "#define dbg_info_kv(s,k,v) ((void)0)\n"
            "#define dbg_warn_kv(s,k,v) ((void)0)\n"
        )
        executable = temporary / "test-xhci"
        command = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-fno-pie", "-no-pie",
                   "-I", str(temporary), str(REPO / "tools/test_xhci.c"),
                   str(REPO / "arch/usb_hid.c"),
                   "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
