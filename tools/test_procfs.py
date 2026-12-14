#!/usr/bin/env python3
"""Test the production procfs with host memory, task and input providers."""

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
    with tempfile.TemporaryDirectory(prefix="antigravity-procfs-") as directory:
        temporary = Path(directory)
        # Leave standard libc headers unshadowed. These are the production
        # interfaces used by procfs and task.h; only their providers are mocked.
        for header in ("procfs.h", "vfs.h", "mount.h", "memory.h", "keyboard.h",
                       "usb.h", "tty.h", "dirent.h", "fd.h", "pipe.h", "net.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        executable = temporary / "test-procfs"
        command = [args.cc, "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-I", str(temporary),
                   str(REPO / "tools/test_procfs.c"), "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
