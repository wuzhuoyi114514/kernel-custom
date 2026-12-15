#!/usr/bin/env python3
"""Run the USB 1.x/2.0 bus driver against a host-side controller model."""

import argparse
from pathlib import Path
import shutil
import subprocess
import tempfile

REPO = Path(__file__).resolve().parent.parent


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--no-sanitize", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="akaos-usb-legacy-") as directory:
        tmp = Path(directory)
        for header in ("usb_hid.h", "usb.h", "keyboard.h", "mouse.h", "pci.h", "memory.h"):
            shutil.copyfile(REPO / "include" / header, tmp / header)
        (tmp / "pit.h").write_text("static inline bool pit_delay_ms(uint32_t n) { return n > 0; }")
        (tmp / "debug.h").write_text("""
#define dbg_info(s,m) ((void)0)
#define dbg_warn(s,m) ((void)0)
#define dbg_info_kv(s,k,v) ((void)0)
#define dbg_warn_kv(s,k,v) ((void)0)
""")
        exe = tmp / "test-usb-legacy"
        cmd = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
               "-fno-omit-frame-pointer", "-I", str(tmp), str(REPO / "tools/test_usb_legacy.c"),
               str(REPO / "arch/usb_hid.c"), "-o", str(exe)]
        if not args.no_sanitize:
            cmd += ["-fsanitize=address,undefined"]
        subprocess.run(cmd, check=True)
        subprocess.run([str(exe)], check=True)


if __name__ == "__main__":
    main()
