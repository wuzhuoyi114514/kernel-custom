#!/usr/bin/env python3
"""Run the production HID interpreter on the host with memory/UB sanitizers."""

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
    with tempfile.TemporaryDirectory(prefix="antigravity-hid-") as directory:
        temporary = Path(directory)
        # Only copy the tested module's public dependencies. Using -Iinclude
        # directly would shadow host libc with this OS's freestanding headers.
        for header in ("usb_hid.h", "usb.h", "mouse.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        executable = temporary / "test-usb-hid"
        command = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-I", str(temporary),
                   str(REPO / "tools/test_usb_hid.c"),
                   str(REPO / "arch/usb_hid.c"), "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
