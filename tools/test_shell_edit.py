#!/usr/bin/env python3
"""Check production kernel shell/TTY editing and framebuffer caret pixels.

Only the keyboard wait and command dispatcher are replaced. The shell helpers
and loop are taken unchanged from main.c, so this also exercises its key routing,
cursor bounds and command submission without executing privileged x86 setup.
"""

import argparse
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


REPO = Path(__file__).resolve().parent.parent


def function_end(source, start):
    """Find a C function's end, ignoring braces in strings and comments."""
    tokens = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|[{}]', re.S)
    depth = 0
    entered = False
    for token in tokens.finditer(source, start):
        if token[0] == "{":
            depth += 1
            entered = True
        elif token[0] == "}":
            depth -= 1
            if entered and depth == 0:
                return token.end()
    raise RuntimeError("unterminated production function")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="cc", help="host C compiler (default: cc)")
    parser.add_argument("--no-sanitize", action="store_true",
                        help="omit address/undefined sanitizers")
    args = parser.parse_args()
    source = (REPO / "src/kernel/main.c").read_text()
    start = source.index("static void shell_emit_prompt(void)\n{")
    loop = source.index("void shell_loop(void)\n{", start)
    shell = source[start:function_end(source, loop)]
    constants = "\n".join(re.search(rf"^#define {name} .*$", source, re.M)[0]
                          for name in ("SHELL_BUF_SIZE", "MAX_HISTORY"))
    history = source[source.index("static char g_history["):source.index("uint32_t g_cwd_inode")]
    reset = re.search(r"^static int g_shell_needs_reset = .*?;", source, re.M)[0]
    tty = (REPO / "arch/tty.c").read_text()
    tty = re.sub(r"^#include .*\n", "", tty, flags=re.M)
    wait = tty.index("static char tty_wait_raw(void)")
    tty = tty[:wait] + """static char tty_wait_raw(void) {
    fbcon_set_cursor_visible(true);
    char c = keyboard_buffer_pop();
    fbcon_set_cursor_visible(false);
    return c;
}
""" + tty[function_end(tty, wait):]
    with tempfile.TemporaryDirectory(prefix="akaos-shell-edit-") as directory:
        temporary = Path(directory)
        for header in ("fbcon.h", "terminal.h", "fb.h", "vga.h", "tty.h"):
            shutil.copyfile(REPO / "include" / header, temporary / header)
        (temporary / "production_shell.inc").write_text(
            constants + "\n" + history + reset + "\n" + shell + "\n")
        (temporary / "production_tty.inc").write_text(tty)
        executable = temporary / "test-shell-edit"
        command = [args.cc, "-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
                   "-fno-builtin", "-fno-omit-frame-pointer", "-I", str(temporary),
                   str(REPO / "tools/test_shell_edit.c"), str(REPO / "arch/fbcon.c"),
                   "-o", str(executable)]
        if not args.no_sanitize:
            command += ["-fsanitize=address,undefined"]
        subprocess.run(command, check=True)
        subprocess.run([str(executable)], check=True)


if __name__ == "__main__":
    main()
