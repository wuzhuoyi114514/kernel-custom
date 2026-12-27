#!/usr/bin/env python3
"""Exercise the production framebuffer console on a padded host framebuffer."""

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
    with tempfile.TemporaryDirectory(prefix="akaos-fbcon-") as directory:
        temporary = Path(directory)
        # Avoid shadowing host libc with the kernel's freestanding headers.
        for header in ("fbcon.h", "terminal.h", "fb.h", "vga.h", "panic.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        executable = temporary / "test-fbcon"
        command = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-I", str(temporary),
                   str(REPO / "tools/test_fbcon.c"),
                   str(REPO / "arch/fbcon.c"), str(REPO / "arch/panic_screen.c"),
                   "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
