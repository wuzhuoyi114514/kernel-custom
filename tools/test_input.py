#!/usr/bin/env python3
"""Test the production keyboard and PS/2 mouse paths using a mocked i8042."""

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
    with tempfile.TemporaryDirectory(prefix="antigravity-input-") as directory:
        temporary = Path(directory)
        # Keep freestanding headers from shadowing host libc. Only debug output
        # and hardware I/O are stubbed; compile the actual production decoders.
        for header in ("keyboard.h", "mouse.h", "usb.h", "io.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        (temporary / "debug.h").write_text(
            "#define dbg_msg(scope, message) ((void)0)\n", encoding="utf-8")
        executable = temporary / "test-input"
        command = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-I", str(temporary),
                   str(REPO / "tools/test_input.c"),
                   str(REPO / "arch/keyboard.c"), str(REPO / "arch/mouse.c"),
                   "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
