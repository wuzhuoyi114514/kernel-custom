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
    with tempfile.TemporaryDirectory(prefix="akaos-input-") as directory:
        temporary = Path(directory)
        # Keep freestanding headers from shadowing host libc. Only debug output
        # and hardware I/O are stubbed; compile the actual production decoders.
        for header in ("keyboard.h", "mouse.h", "usb.h", "io.h", "input64.h", "aka_wm.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        (temporary / "debug.h").write_text(
            "#define dbg_msg(scope, message) ((void)0)\n", encoding="utf-8")
        executable = temporary / "test-input"
        compiler = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                    "-fno-omit-frame-pointer"]
        if not args.no_sanitize:
            compiler += ["-fsanitize=address,undefined"]
        command = [*compiler, "-I", str(temporary), str(REPO / "tools/test_input.c"),
                   str(REPO / "arch/keyboard.c"), str(REPO / "arch/mouse.c"),
                   "-o", str(executable)]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)
        # Build the native queue with kernel headers, then link it to the
        # same mocked controller and exercise both sides of the grab.
        obj = temporary / "input.o"
        flags = ["-DAG_NATIVE64", "-D__KERNEL__", "-ffreestanding", "-I", str(REPO / "include")]
        subprocess.run([*compiler, *flags, "-c", str(REPO / "kernel64/input.c"),
                        "-o", str(obj)], check=True)
        subprocess.run([*command, "-DAG_NATIVE64", str(obj)], check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
