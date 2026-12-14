#!/usr/bin/env python3
"""Run the production AML _S5 decoder with host sanitizers."""

from pathlib import Path
import subprocess
import tempfile


REPO = Path(__file__).resolve().parent.parent


def main():
    with tempfile.TemporaryDirectory(prefix="antigravity-acpi-aml-") as directory:
        temporary = Path(directory)
        executable = temporary / "test-acpi-aml"
        command = ["cc", "-std=c11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-omit-frame-pointer", "-idirafter", str(REPO / "include"),
                   str(REPO / "tools/test_acpi_aml.c"), str(REPO / "arch/acpi_aml.c"),
                   "-o", str(executable), "-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
