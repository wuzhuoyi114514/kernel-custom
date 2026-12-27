#!/usr/bin/env python3
"""Boot disposable stage-four roots twice. Only the optional ESP-AT UART is modelled here."""
import argparse
import array
import fcntl
import hashlib
import json
import os
from pathlib import Path
import re
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time

from test_uefi_boot import QMP, REPO
from test_console_scroll import load_font
from mk_efi_image import boot_entries, debugfs


def check(condition, details):
    if not condition:
        raise RuntimeError(details)


def check_seed_permissions(seed):
    """Check guest IDs and modes before upgrades or login can change them."""
    entries = boot_entries(seed, ('home', 'var'))
    expected = {
        'home/user': (0o40700, 1000, 1000),
        'root': (0o40700, 0, 0),
        'tmp': (0o41777, 0, 0),
        'var/tmp': (0o41777, 0, 0),
        'etc/sudoers': (0o100440, 0, 0),
        'usr/bin/login': (0o100755, 0, 0),
    }
    for name in ('passwd', 'su', 'sudo'):
        expected['usr/bin/' + name] = (0o104755, 0, 0)
    for path, wanted in expected.items():
        check(entries.get(path) == wanted, (path, entries.get(path), wanted))
    print('PASS Stage4 seed ownership, private homes, sticky directories and setuid modes', flush=True)


def modem(conn, errors):
    """Exercise the real COM2 guest driver and parser with fragmented ESP-AT replies."""
    joined = False
    try:
        with conn, conn.makefile('rb') as stream:
            while line := stream.readline():
                line = line.strip()
                reply = b'OK\r\n'
                if line == b'AT+CWJAP="lab","demo-only"':
                    joined = True
                    reply = b'WIFI CONNECTED\r\nWIFI GOT IP\r\n' + reply
                elif line == b'AT+CWJAP?' and joined:
                    reply = b'+CWJAP:"lab","02:01:02:03:04:05",1,-50\r\n' + reply
                elif line == b'AT+CIFSR' and joined:
                    reply = b'+CIFSR:STAIP,"192.0.2.7"\r\n' + reply
                elif line == b'AT+CWLAP':
                    reply = b'+CWLAP:(3,"lab",-44,"02:01:02:03:04:05",1)\r\n' + reply
                elif line == b'AT+CWQAP':
                    joined = False
                elif line.startswith(b'AT+CIPSEND=') and joined:
                    conn.sendall(b'OK\r\n>')
                    request = stream.read(int(line.split(b'=')[1]))
                    check(request.startswith(b'GET / HTTP/1.0\r\nHost: test.local\r\n'), request)
                    reply = b'SEND OK\r\n+IPD,11:hello radio\r\nCLOSED\r\n'
                elif line not in (b'AT', b'ATE0', b'AT+CWMODE=1', b'AT+CIPMUX=0',
                                  b'AT+CIPSTART="TCP","test.local",80'):
                    reply = b'ERROR\r\n'
                for offset in range(0, len(reply), 8):
                    conn.sendall(reply[offset:offset + 8])
                    time.sleep(.012)
    except Exception as exc:
        errors.append(exc)


def linux_tools(expect):
    def ok(command, expected):
        expect(command, expected)
        expect('echo $?', '0\n')

    ok("bash -c 'printf \"bash-%s\\n\" \"$((6*7))\" | cat'", 'bash-42\n')
    ok("zsh -f -c 'zmodload zsh/zle && print zsh-$((6*7)) | cat'", 'zsh-42\n')
    ok("fish -c 'printf \"fish-%s\\n\" (math 6 x 7) | cat'", 'fish-42\n')
    ok('echo akaos-tools > tool-input', '')
    ok('file -S tool-input', 'ASCII text')
    ok("echo '{\"x\": 42}' | jq -Mr .x", '42\n')
    ok("echo '6*7' | bc", '42\n')
    ok('xxd -p tool-input', '616b616f732d746f6f6c730a\n')
    ok('less tool-input | cat', 'akaos-tools\n')
    ok('zip -q tool-test.zip tool-input', '')
    ok('unzip -p tool-test.zip tool-input', 'akaos-tools\n')
    ok('zstd -q -o tool-input.zst tool-input', '')
    ok('zstd -d -c tool-input.zst', 'akaos-tools\n')
    ok('lz4 -q -z tool-input tool-input.lz4', '')
    ok('lz4 -q -d -c tool-input.lz4', 'akaos-tools\n')
    ok('rm tool-input tool-test.zip tool-input.zst tool-input.lz4', '')
    print('PASS Linux shells, Zsh modules, file, JSON, pager and compression tools', flush=True)


def screenshot(qmp, output, name):
    # PPM output avoids third-party host dependencies.
    path = output / (name + '.ppm')
    time.sleep(.6)
    qmp.call('screendump', {'filename': str(path)})
    with path.open('rb') as fp:
        check(fp.readline().strip() == b'P6', path)
        w, h = map(int, fp.readline().split())
        check(fp.readline().strip() == b'255', path)
        data = fp.read()
    check(len(data) == w * h * 3 and w >= 800 and h >= 600, (w, h))
    return w, h, data


def interactive_shells(prompt, qmp, output):
    # Serial still carries terminal controls. Verify the actual GOP glyphs,
    # including the line editor's redraws, after both programs return to sh.
    prompt('clear')
    for shell in ('zsh', 'fish'):
        marker = shell + '-ok'
        data = prompt(f'{shell}\necho {marker}\nexit')
        check(marker + '\n' in data, (shell, data[-500:]))
    width, _, pixels = screenshot(qmp, output, 'interactive-shells')
    glyphs = {bytes(g): chr(32 + i) for i, g in enumerate(load_font())}

    def cell(x, y):
        rows = []
        for row in range(8):
            offset = ((8 * y + row) * width + 8 * x) * 3
            bits = 0
            for col in range(8):
                at = offset + 3 * col
                bits = 2 * bits + int(any(pixels[at:at + 3]))
            rows.append(bits)
        return glyphs.get(bytes(rows), '?')

    lines = [''.join(cell(x, y) for x in range(width // 8)).rstrip() for y in range(16)]
    for shell in ('zsh', 'fish'):
        marker = shell + '-ok'
        check(marker in lines, lines)
        idx = lines.index(marker)
        command = lines[idx - 1]
        check(command.endswith('echo ' + marker) and '?' not in command and '[' not in command, lines)
        check(lines[idx + 1] == command[:-len('echo ' + marker)] + 'exit', lines)
    print('PASS interactive Zsh and fish prompts, commands and GOP pixels', flush=True)


def accounts(prompt, expect):
    """Exercise the commands through the console and real setuid executables."""
    def ok(command, expected=''):
        expect(command, expected)
        expect('echo $?', '0\n')

    def secret(value, suffix='$ '):
        out = prompt(value, suffix)
        check(value not in out, 'account password echoed')
        return out

    ok('/usr/bin/credentials', 'credentials PASS')
    ok('useradd -m -u 1100 -G sudo alice')
    ok('useradd -m -u 1101 bob')
    expect('useradd -u 1100 duplicate', 'uid unavailable')
    expect("useradd -c 'bad:field' injected", 'invalid account field')
    expect('useradd -G missing badgroup', 'invalid supplementary groups')
    expect('groups badgroup', 'no such user')
    ok('groups alice', 'alice : alice sudo\n')
    ok('stat -c %u:%g:%a /home/alice', '1100:1100:700\n')
    expect('passwd -u alice', 'set a password before unlocking')
    prompt('passwd alice', 'New password: ')
    secret('alice-first-pass', 'Retype new password: ')
    check('updated successfully' in secret('alice-first-pass'), 'initial password change failed')
    ok('su - alice')
    ok('pwd', '/home/alice\n')
    ok('whoami', 'alice\n')
    ok('groups', 'alice sudo\n')
    expect('useradd denied', 'permission denied')
    expect('userdel bob', 'permission denied')
    expect('passwd root', 'permission denied')
    expect('passwd -l', 'only root')
    expect('cat /etc/shadow', 'cannot open')
    expect('sudo -n whoami', 'a password is required')
    prompt('sudo whoami', '[sudo] password for alice: ')
    check('root\n' in secret('alice-first-pass'), 'authorized sudo failed')
    prompt('sudo -u bob id', '[sudo] password for alice: ')
    out = secret('alice-first-pass')
    check('uid=1101(bob) gid=1101(bob)' in out and '(sudo)' not in out, out)
    prompt('su -c whoami root', 'Password: ')
    check('Authentication failure' in secret('wrong-password', 'Password: '), 'su accepted bad password')
    check('root\n' in secret('s4-test-root'), 'su target password failed')
    prompt('passwd', 'Current password: ')
    check('authentication failure' in secret('wrong-password'), 'passwd accepted bad current password')
    prompt('passwd', 'Current password: ')
    secret('alice-first-pass', 'New password: ')
    secret('alice-second-pass', 'Retype new password: ')
    check('updated successfully' in secret('alice-second-pass'), 'self password change failed')
    ok('exit 0')
    ok('stat -c %u:%g:%a /etc/shadow', '0:0:600\n')
    ok('passwd -l alice')
    ok('su - bob')
    expect('sudo -n whoami', 'not in the sudoers file')
    prompt('su alice', 'Password: ')
    secret('alice-second-pass', 'Password: ')
    secret('alice-second-pass', 'Password: ')
    check('Authentication failure' in secret('alice-second-pass'), 'locked password accepted')
    ok('exit 0')
    ok('passwd -u alice')
    ok("echo 'alice ALL=(ALL) /usr/bin/whoami' > /etc/sudoers")
    ok('su - alice')
    expect('sudo -n whoami', 'unsupported matching sudoers rule')
    ok('exit 0')
    ok("echo 'root ALL=(ALL:ALL) ALL' > /etc/sudoers")
    ok("echo '%sudo ALL=(ALL:ALL) ALL' >> /etc/sudoers")
    expect('sudo -u 4294967296 whoami', 'unknown user')
    ok('mkdir /home/alice/nested')
    ok('echo data > /home/alice/nested/file')
    ok("echo 'staff:x:2222:bob, alice' >> /etc/group")
    ok('userdel -r alice')
    expect('groups alice', 'no such user')
    ok("bash -c 'test ! -e /home/alice'")
    check('alice' not in prompt('cat /etc/group').split('\n', 1)[1], 'stale group membership')
    ok('groups bob', 'bob : bob staff\n')
    ok('userdel -r bob')
    expect('userdel root', 'is root')
    ok('useradd -m -u 1102 persisted')
    prompt('passwd persisted', 'New password: ')
    secret('persisted-password', 'Retype new password: ')
    check('updated successfully' in secret('persisted-password'), 'persistent account password failed')
    print('PASS account creation/deletion, passwords, su, sudo, groups and credential isolation', flush=True)


def desktop(prompt, qmp, output, gpu):
    interactive_shells(prompt, qmp, output)
    prompt(r"""zsh -fc 'printf "\033[31mRED\033[0m\n"' > color.txt""")
    has_info = '/usr/bin/wayland-info' in prompt('ls /usr/bin/wayland-info').splitlines()
    registry = 'wayland-info' if has_info else 'wayland-demo --globals'
    check('wltest passed' in prompt('wltest'), 'shared mappings, fork or descriptor passing')
    check('wayland ABI PASS' in prompt('wayland-abi'), 'Linux local socket and memfd ABI')
    check('apps ABI PASS' in prompt('apps-abi'),
          'Linux file, mmap, locking, eventfd and IPv4 datagram ABI')
    prompt('desktop', 'desktop ready (virgl)\n' if gpu else 'desktop ready (GOP)\n')
    w, h, image = screenshot(qmp, output, 'desktop')
    for rgb in ('142539', 'fff8e6', 'f2f6fb'):
        check(image.count(bytes.fromhex(rgb)) > 10000, f'missing application color {rgb}')
    qmp.type_command('desk test')
    _, _, saved = screenshot(qmp, output, 'saved')
    check(saved != image, 'notes pixels unchanged')
    # Select Terminal from the dock, irrespective of process startup order.
    position = [w // 2, h // 2]
    def move(dx, dy):
        while dx or dy:
            x, y = max(-70, min(70, dx)), max(-70, min(70, dy))
            qmp.mouse(x, y)
            position[0] += x
            position[1] += y
            dx -= x
            dy -= y
            time.sleep(.08)

    def move_to(x, y):
        move(x - position[0], y - position[1])

    def click():
        qmp.mouse(button='left', down=True)
        time.sleep(.15)
        qmp.mouse(button='left', down=False)
        time.sleep(.25)

    move(-116, h // 2 - 38)
    click()
    qmp.type_command('echo hello > terminal.txt')
    time.sleep(.4)
    qmp.type_command('cat terminal.txt')
    qmp.type_command('cat color.txt')
    _, _, terminal = screenshot(qmp, output, 'terminal')
    check(terminal.count(bytes.fromhex('e76769')) >= 40, 'ANSI red output missing from Terminal')
    check(terminal != saved, 'terminal pixels unchanged')
    qmp.type_command(registry + ' > wayland-info.txt 2>&1')
    time.sleep(.5)
    qmp.type_command('weston-simple-shm > weston.txt 2>&1 &')
    x, y = w // 2 - 130, h // 2 - 202
    def content(frame, width=250, height=250):
        return b''.join(frame[3 * (j * w + x):3 * (j * w + x + width)]
                        for j in range(y + 30, y + 30 + height))
    rendered = False
    for _ in range(30):
        _, _, weston = screenshot(qmp, output, 'linux-weston')
        weston_pixels = content(weston)
        rendered = len(set(weston_pixels[i:i+3] for i in range(0, len(weston_pixels), 3))) > 100
        if rendered:
            break
    if not rendered:
        qmp.send_key('esc')
        prompt()
        details = prompt('ps') + prompt('cat weston.txt') + prompt('cat wayland-info.txt')
        check(False, 'Linux Wayland startup failed\n' + details)
    check(rendered, 'unmodified weston-simple-shm did not render its gradient')
    _, _, animated = screenshot(qmp, output, 'linux-weston-frame')
    check(content(weston) != content(animated), 'Weston frame callbacks did not advance animation')
    move_to(x + 250 - 15, y + 15)
    click()
    move_to(w // 2 - 116, h - 38)
    click()
    def wait_color(name, rgb):
        for _ in range(30):
            _, _, frame = screenshot(qmp, output, name)
            if frame.count(bytes.fromhex(rgb)) > 20000:
                return frame
        check(False, f'Linux client did not display {rgb} in {name}')

    for attempt in range(2):
        qmp.type_command('wayland-demo > demo.txt 2>&1 &')
        wait_color(f'linux-demo-{attempt}', '24b5a5')
        qmp.send_key('a')
        wait_color(f'linux-key-{attempt}', '7c54c4')
        move_to(x + 100, y + 100)
        click()
        wait_color(f'linux-pointer-{attempt}', 'ffa345')
        move_to(x + 280 - 15, y + 15)
        click()
        move_to(w // 2 - 116, h - 38)
        click()
    # Click in the Files client's content area. First row opens '..'.
    move(116 + 95, -(h // 2 - 38) - 265 + 30 + 38)
    click()
    _, _, files = screenshot(qmp, output, 'files')
    x, y = w // 2 + 40, h // 2 - 265 + 30
    def path_bar(frame):
        return b''.join(frame[3 * (j * w + x):3 * (j * w + x + 300)] for j in range(y, y + 26))
    check(path_bar(files) != path_bar(terminal), 'wl_pointer click did not change directory')
    qmp.send_key('tab')
    time.sleep(.2)
    qmp.send_key('esc')
    check('desktop closed' in prompt(), 'failed desktop exit')
    check('desk test' in prompt('cat notes.txt'), 'wl_keyboard note not persisted')
    check('hello\n' in prompt('cat terminal.txt'), 'terminal command did not execute')
    info = prompt('cat wayland-info.txt')
    check(all(name in info for name in ('wl_compositor', 'wl_shm', 'xdg_wm_base', 'wl_seat', 'wl_output')),
          registry + ' failed to enumerate globals')
    demo = prompt('cat demo.txt')
    check(all(text in demo for text in ('wayland-demo ready', 'key a', 'button 272', 'wayland-demo closed')),
          'libwayland client did not complete input and close lifecycle')
    weston = prompt('cat weston.txt')
    check('error' not in weston.lower() and 'failed' not in weston.lower(), weston)
    print('PASS unmodified Linux Wayland clients, animation, XKB keyboard, pointer and reconnect', flush=True)
    print('PASS Wayland buffers, keyboard, pointer, dock, terminal and saved note', flush=True)


def hyprland_runtime(prompt, expect):
    def status_ok():
        out = prompt('echo $?')
        check(out == 'echo $?\n0\n', out)

    expect('Hyprland --version', 'Hyprland ')
    status_ok()
    # hyprctl's help intentionally exits with status 1.
    expect('hyprctl --help', 'usage: hyprctl')
    prompt('/usr/bin/mkdir -m 700 /home/user/hypr-run')
    status_ok()
    expect('/usr/bin/env XDG_RUNTIME_DIR=/home/user/hypr-run LANG=C.UTF-8 '
           'HYPRLAND_NO_CRASHREPORTER=1 Hyprland --verify-config -c /etc/hypr/hyprland.lua',
           '\nconfig ok\n')
    status_ok()
    print('PASS Hyprland and hyprctl execute and Hyprland validates the guest config', flush=True)
    expect('wayland-event-abi', 'Wayland ABI PASS\n')
    status_ok()
    expect('/usr/bin/env LIBGL_ALWAYS_SOFTWARE=1 egl-abi', 'EGL ABI PASS\n')
    status_ok()
    print('PASS Wayland event descriptors and Mesa surfaceless EGL pixel readback', flush=True)


def start_background_desktop(prompt, expect):
    prompt('desktop > desktop.log 2>&1 &')
    expect("/usr/bin/timeout 20 bash -c 'until grep -q \"desktop ready\" desktop.log; do sleep 1; done; echo desktop-ready'",
           'desktop-ready\n')


def aquamarine_output(prompt, expect):
    start_background_desktop(prompt, expect)
    expect('/usr/bin/env AQ_STAGE4_SHM=1 XDG_RUNTIME_DIR=/tmp '
           'WAYLAND_DISPLAY=/tmp/wayland-compositor-0 LD_LIBRARY_PATH=/opt/aq-test aquamarine-shm',
           'Aquamarine shm PASS\n')
    check(prompt('echo $?') == 'echo $?\n0\n', 'Aquamarine probe exited with an error')
    print('PASS Aquamarine presented three wl_shm frames in the Stage4 desktop', flush=True)


# Observe the public launcher without starting a desktop or a demo for it.
HYPRLAND_OBSERVER = '''set -eu
export XDG_RUNTIME_DIR="/tmp/h-$UID" WAYLAND_DISPLAY=wayland-1
/usr/bin/timeout 120 bash -c 'until wayland-demo --globals > globals.log 2>&1; do sleep 1; done'
if [ "$1" = kill ]; then
    while read -r pid tid ppid state ticks name; do
        if [ "$pid" = "$tid" ] && [ "$name" = /opt/hyprland/Hyprland ]; then
            kill -KILL "$pid"
            exit 0
        fi
    done < /proc/tasks
    exit 1
fi
grep -q xdg_wm_base globals.log
hyprctl -i 0 monitors > hyprctl.log 2>&1
/usr/bin/timeout 60 bash -c 'until grep -q "wayland-demo ready" "$XDG_RUNTIME_DIR/demo.log" 2>/dev/null; do sleep 1; done'
if [ "$1" = direct ]; then
    cat /proc/tasks > tasks.log
    WAYLAND_DISPLAY=/tmp/wayland-compositor-0 wayland-demo --globals > outer.log 2>&1 || :
fi
echo hyprland-client-ready
if [ "$1" = kitty ]; then
    for ((i=0; i<240; i++)); do
        cat /proc/tasks > tasks.log
        if grep -q '/bin/bash$' tasks.log && hyprctl -i 0 clients > clients.log 2>&1 && grep -iq 'class: kitty' clients.log; then
            echo kitty-window-ready
            exit 0
        fi
        sleep 1
    done
    echo kitty-window-timeout
fi
'''


def key_state(qmp, key, down):
    event = {'type': 'key', 'data': {'key': {'type': 'qcode', 'data': key}, 'down': down}}
    qmp.call('input-send-event', {'events': [event]})
    time.sleep(.08)


def direct_input(prompt, expect, qmp, output):
    expect('wayland-abi --console', 'console output ABI PASS')
    prompt('wayland-abi --input', suffix='raw input ready\n')
    for key in ('meta_l', 'meta_r'):
        qmp.send_key(key)
        time.sleep(.15)
    for key in ('meta_l', 'a', 'b'):
        key_state(qmp, key, True)
    for key in ('a', 'meta_l', 'b'):
        key_state(qmp, key, False)
    for _ in range(3):
        qmp.send_key('c')
        time.sleep(.12)
    key_state(qmp, 'd', True)
    log = prompt(suffix='EV_KEY 32 2\n', timeout=15) + 'EV_KEY 32 2\n'
    key_state(qmp, 'd', False)
    qmp.mouse(12, -9, button='left', down=True)
    time.sleep(.15)
    qmp.mouse(button='left', down=False)
    time.sleep(.15)
    qmp.send_key('esc')
    log += prompt(timeout=15)
    (output / 'raw-input.log').write_text(log)
    keys = [(int(code), int(value)) for code, value in re.findall(r'EV_KEY (\d+) (\d+)', log)]
    expected = [(125, 1), (125, 0), (126, 1), (126, 0),
                (125, 1), (30, 1), (48, 1), (30, 0), (125, 0), (48, 0)]
    expected += [(46, 1), (46, 0)] * 3 + [(32, 1), (32, 0), (272, 1), (272, 0), (1, 1), (1, 0)]
    check([k for k in keys if k != (32, 2)] == expected, log)
    check('EV_REL 0 12\n' in log and 'EV_REL 1 -9\n' in log and 'raw input PASS' in log, log)
    print('PASS raw frames, both Meta keys, overlapping keys, rapid presses, repeat and relative mouse', flush=True)


def kitty_session(prompt, expect, qmp, output):
    expect('pty-abi', 'PTY ABI PASS')
    version = re.sub(r'\x1b\[[0-9;]*m', '', prompt('kitty --version'))
    check(re.search(r'^kitty \d+\.\d+\.\d+', version, re.M), version)
    print('PASS PTY, executable path resolution and Kitty launcher', flush=True)
    prompt('bash /tmp/hyprland-observer kitty 2>observer.log &')
    startup = prompt('Hyprland', suffix='hyprland-client-ready\n', timeout=420)
    check('direct GOP' in startup, startup)
    print('PASS direct Hyprland ready, launching Kitty with Super+T', flush=True)
    qmp.send_key('meta_l', 't')
    prompt(suffix='kitty-window-ready\n', timeout=480)
    time.sleep(2)
    _, _, before = screenshot(qmp, output, 'kitty-window')
    qmp.type_command('echo kittyok > /tmp/kittyok')
    qmp.type_command('echo kittyok')
    time.sleep(2)
    _, _, after = screenshot(qmp, output, 'kitty-command')
    check(before != after, 'Kitty screen did not update after input')
    qmp.type_command('exit')
    time.sleep(2)
    qmp.send_key('esc')
    prompt(timeout=120)
    expect('cat /tmp/kittyok', 'kittyok\n')
    print('PASS Kitty Wayland window and interactive Bash command via USB keyboard', flush=True)


def hyprland_session(prompt, expect, qmp, output, mode):
    direct = mode == 'direct'
    expect('wayland-abi', 'wayland ABI PASS')
    print('PASS guest memfd seals, CLOEXEC duplication, cross-process SCM_RIGHTS and Unix socket timeout', flush=True)
    if mode == 'kitty':
        kitty_session(prompt, expect, qmp, output)
        return
    if direct:
        direct_input(prompt, expect, qmp, output)
        prompt('bash /tmp/hyprland-observer kill 2>kill.log &')
        killed = prompt('Hyprland', timeout=300)
        check('Hyprland exited with status 137' in killed, killed)
        qmp.type_command('echo restored')
        check('echo restored\nrestored\n' in prompt(timeout=20), 'missing USB console echo after SIGKILL')
        expect('wayland-abi --console', 'console output ABI PASS')
        print('PASS SIGKILL of direct Hyprland, USB console echo and display reacquisition', flush=True)
    expect('hyprland-stage4 --version', 'Hyprland 0.57.2')
    expect('Hyprland --version', 'Hyprland 0.57.2')
    expect('Hyprland --verify-config', '\nconfig ok\n')
    print('PASS both Stage4 launchers and config validation without a desktop', flush=True)
    prompt(f'bash /tmp/hyprland-observer {mode} 2>observer.log &')
    startup = prompt('Hyprland' if direct else 'Hyprland --nested', suffix='hyprland-client-ready\n', timeout=300)
    backend = 'direct GOP' if direct else 'started desktop'
    check(f'{backend}, log /tmp/h-1000/hyprland.log' in startup, startup)
    print(f'PASS {mode} Hyprland startup, Wayland registry and automatic demo', flush=True)

    def wait_color(name, color, timeout=60):
        pixel = bytes.fromhex(color)
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            w, h, frame = screenshot(qmp, output, name)
            if frame.count(pixel) >= 5000:
                hits = [(x, y) for y in range(0, h, 8) for x in range(0, w, 8)
                        if frame[3 * (y * w + x):3 * (y * w + x + 1)] == pixel]
                if hits:
                    if direct and name == 'hyprland-window':
                        # Target the interior, away from the surface boundary.
                        return w, h, tuple(sum(axis) // len(hits) for axis in zip(*hits))
                    return w, h, hits[len(hits) // 2]
            time.sleep(.15)
        raise RuntimeError(f'missing {color} in {name}')

    w, h, (x, y) = wait_color('hyprland-window', '24b5a5')
    if direct:
        # Fast USB motion can be coalesced while software rendering is busy.
        # Recheck the visible cursor after each small relative movement.
        deadline = time.monotonic() + 150
        previous = None
        while True:
            _, _, frame = screenshot(qmp, output, 'hyprland-focus')
            # The software cursor is the only black shape inside the border.
            cursor = frame.find(b'\0\0\0' * 2)
            check(cursor >= 0, 'missing software cursor')
            cy, cx = divmod(cursor // 3, w)
            check(time.monotonic() < deadline, ('cursor missed client', cx, cy, x, y))
            # Software compositing can take longer than the screenshot
            # interval. Don't queue another delta against a stale position.
            if previous == (cx, cy):
                continue
            if abs(x - cx) < 65 and abs(y - cy) < 45:
                break
            previous = cx, cy
            qmp.mouse(max(-95, min(95, x - cx)), max(-95, min(95, y - cy)))
    else:
        dx, dy = x - w // 2, y - h // 2
        while dx or dy:
            sx, sy = max(-70, min(70, dx)), max(-70, min(70, dy))
            qmp.mouse(sx, sy)
            dx, dy = dx - sx, dy - sy
            time.sleep(.08)
    qmp.send_key('a')
    wait_color('hyprland-key', '7c54c4')
    if direct:
        for key in ('meta_l', 'meta_r'):
            key_state(qmp, key, True)
            key_state(qmp, key, False)
        key_state(qmp, 'meta_l', True)
        key_state(qmp, 'a', True)
        key_state(qmp, 'meta_l', False)
        key_state(qmp, 'a', False)
        qmp.send_key('b')
        time.sleep(.3)
    qmp.mouse(button='left', down=True)
    time.sleep(.15)
    qmp.mouse(button='left', down=False)
    wait_color('hyprland-pointer', 'ffa345')
    qmp.send_key('esc')
    prompt()
    check(prompt('echo $?') == 'echo $?\n0\n', 'Hyprland did not exit cleanly')
    if direct:
        qmp.type_command('echo normal')
        check('echo normal\nnormal\n' in prompt(timeout=20), 'missing USB console echo after normal exit')
        expect('wayland-abi --console', 'console output ABI PASS')
        tasks = prompt('cat tasks.log')
        check('/opt/hyprland/Hyprland' in tasks and '/usr/bin/desktop' not in tasks, tasks)
        expect('cat outer.log', 'wayland-demo connect: Connection refused')
        print('PASS no outer desktop process or compositor socket', flush=True)
    else:
        expect('cat /tmp/h-1000/desktop.log', 'desktop closed')
    expect('cat globals.log', 'xdg_wm_base')
    demo = prompt('cat /tmp/h-1000/demo.log')
    check(all(s in demo for s in ('wayland-demo ready', 'key a', 'button 272')), demo)
    if direct:
        events = re.findall(r'keycode (\d+) (\d) super=(\d)', demo)
        check([(code, value) for code, value, _ in events if code in ('125', '126')] ==
              [('125', '1'), ('125', '0'), ('126', '1'), ('126', '0'), ('125', '1'), ('125', '0')], demo)
        check(('30', '1', '1') in events and ('30', '0', '0') in events and ('48', '1', '0') in events, demo)
        check('button 272 1' in demo and 'button 272 0' in demo, demo)
        print('PASS Wayland Meta_L/Meta_R, Super+A, modifier release order and button release', flush=True)
    print('PASS Hyprland rendered a Wayland client and delivered keyboard and pointer events', flush=True)
    if direct:
        monitors = prompt('cat hyprctl.log')
        check('Monitor GOP-1 ' in monitors and f'{w}x{h}@' in monitors and 'Monitor WAYLAND-' not in monitors, monitors)
    else:
        expect('cat hyprctl.log', 'Monitor WAYLAND-1')
    print(f'PASS hyprctl queried the {mode} output over IPC', flush=True)


def boot(build, output, root, device, restart, gpu, upgrade_only=False, single_usb=False,
         wayland_only=False, hyprland_only=False, aquamarine_only=False, hyprland_graphics=False,
         drm_only=False):
    usb = device == 'usb0'
    nic = 'e1000' if usb else 'rtl8139'
    esp = f'file={root}' if single_usb else f'snapshot=on,file={build / (device + ".img")}'
    name = ('runusb' if single_usb else device) + ('-restart' if restart else '')
    audio = output / (name + '.wav')
    with tempfile.TemporaryDirectory() as temp, (output / (name + '.log')).open('wb') as log:
        qmp_path = Path(temp) / 'qmp'
        modem_path = Path(temp) / 'modem'
        firmware = 'snapshot=on,file=ovmf/OVMF_VARS.4m.fd'
        if hyprland_only:
            esp_copy = Path(temp) / 'esp.img'
            vars_copy = Path(temp) / 'vars.fd'
            shutil.copyfile(build / (device + '.img'), esp_copy)
            shutil.copyfile(REPO / 'ovmf/OVMF_VARS.4m.fd', vars_copy)
            esp = f'file={esp_copy}'
            firmware = f'file={vars_copy}'
        command = [
            'qemu-system-x86_64', '-machine', 'q35,i8042=off', '-cpu', 'max',
            '-m', '1536' if hyprland_only else '512',
            '-smp', '2', '-no-reboot', '-monitor', 'none', '-serial', 'stdio',
            '-nic', f'user,model={nic}',
            '-global', 'q35-pcihost.pci-hole64-size=0', '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
            '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
            '-drive', f'if=pflash,format=raw,{firmware}',
            '-drive', f'if=none,id=esp,format=raw,{esp}',
            '-device', 'qemu-xhci,id=xhci', '-device', 'usb-storage,bus=xhci.0,drive=esp,bootindex=1',
            '-device', 'usb-kbd,bus=xhci.0', '-device', 'usb-mouse,bus=xhci.0',
        ]
        if not hyprland_only:
            command += ['-serial', f'unix:{modem_path},server=on,wait=off']
        if not hyprland_only or hyprland_graphics:
            command += ['-qmp', f'unix:{qmp_path},server=on,wait=off']
        if not single_usb:
            command += ['-drive', f'if=none,id=root,format=raw,file={root}',
                        '-device', 'usb-storage,bus=xhci.0,drive=root' if usb else 'nvme,drive=root,serial=akaos']
        if drm_only:
            command += ['-vga', 'std', '-device', 'edu']
        if gpu:
            command += ['-vga', 'none', '-device', 'virtio-vga-gl', '-display', f'egl-headless,rendernode={gpu}']
        else:
            command += ['-display', 'none']
        if not usb and not restart and not hyprland_only:
            command += ['-audiodev', f'wav,id=sound,path={audio}', '-device', 'AC97,audiodev=sound']
        proc = subprocess.Popen(command, cwd=REPO, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        qmp = None
        errors = []

        def send_bytes(wire):
            proc.stdin.write(wire)
            proc.stdin.flush()

        def receive(wait):
            if select.select([proc.stdout], [], [], wait)[0]:
                chunk = os.read(proc.stdout.fileno(), 4096)
                check(chunk, f'{name} QEMU stopped while reading serial output')
                log.write(chunk)
                log.flush()
                return chunk
            return b''

        def send(line, echoed=False):
            wire = line.encode()
            if not hyprland_graphics:
                send_bytes(wire + b'\n')
                return b''
            # The guest polls COM1. Wait for its echo before sending the
            # next shell character, and enter passwords without echo checks.
            data = b''
            for index, char in enumerate(wire):
                byte = bytes((char,))
                send_bytes(byte)
                if not echoed:
                    time.sleep(.04)
                    continue
                chunk = receive(10)
                data += chunk
                check(chunk == byte, f'{name} serial echo at byte {index} of {line!r}: {chunk!r}')
            send_bytes(b'\n')
            return data

        def prompt(line=None, suffix='$ ', timeout=100, echoed=True, expected_fault=None):
            data = send(line, echoed=echoed) if line is not None else b''
            end = time.monotonic() + timeout
            while not data.replace(b'\r', b'').endswith(suffix.encode()):
                check(time.monotonic() < end, f'{name} timeout waiting for {suffix!r} {data[-400:]!r}')
                data += receive(.3)
                check(not any(token in data for token in (b'PANIC', b'user exception=', b'kernel exception',
                                                         b'wltest failed', b'Traceback',
                                                         b'credentials FAIL')),
                      data[-500:])
                if expected_fault is None:
                    check(b'Linux signal=' not in data, data[-500:])
            if expected_fault is not None:
                faults = re.findall(rb'Linux signal=[^\r\n]*', data)
                check(len(faults) == 1 and re.fullmatch(expected_fault, faults[0]), data[-500:])
            return data.decode(errors='replace').replace('\r', '')[:-len(suffix)]

        def expect(line, expected):
            out = prompt(line)
            check(out.startswith(line + '\n') and expected in out[len(line) + 1:], (line, out))

        def login(user):
            prompt(user, 'Password: ')
            secret = 's4-test-' + user
            check(secret not in prompt(secret, echoed=False), 'password echoed')
            expect('whoami', user + '\n')

        def poweroff():
            send('poweroff', echoed=True)
            check(proc.wait(timeout=40) == 0, f'{name} failed to power off')

        try:
            if not hyprland_only or hyprland_graphics:
                qmp = QMP(qmp_path, proc, time.monotonic() + 40)
            info = prompt(suffix='login: ' if restart else 'New password: ')
            check(('ext2 root USB' if usb else 'ext2 root NVMe') in info, info)
            if not restart:
                check('[  OK  ] Reached target Multi-User System.' in info, info)
                check(re.search(r'AkaOS boot completed in \d+\.\d{3}s\.\n', info), info)
            if gpu:
                check('virgl BLIT readback OK' in info, info)
            if not restart:
                for user in ('root', 'user'):
                    secret = 's4-test-' + user
                    check(secret not in prompt(secret, 'Repeat password: ', echoed=False), 'password echoed')
                    check(secret not in prompt(secret, 'login: ' if user == 'user' else 'New password: ',
                                               echoed=False), 'password echoed')
            if single_usb:
                check('AkaOS native x86_64' in info and 'init /sbin/init pid=1' in info, info)
                login('user')
                expect('cat /proc/cmdline', 'init=/sbin/init root=/dev/usb0\n')
                expect('cat /proc/mounts', '/dev/usb0 / ext2 rw')
                expect('initctl status', '/usr/bin/login')
                expect('input', 'PS2Initialized: 0')
                if not restart:
                    qmp.type_command('echo stage4-usb > saved.txt')
                    prompt()
                expect('cat saved.txt', 'stage4-usb\n')
                prompt('exit', 'login: ')
                login('root')
                poweroff()
                print(f'PASS {name} single USB boot, login, USB input, persistence and poweroff', flush=True)
                return
            if restart:
                login('user')
                expect('cat reboot.txt', device + '\n')
                prompt('su - persisted', 'Password: ')
                check('persisted-password' not in prompt('persisted-password'), 'password echoed')
                expect('whoami', 'persisted\n')
                expect('pwd', '/home/persisted\n')
                prompt('exit')
                if not usb:
                    expect('cat notes.txt', 'desk test')
                    expect('sample', 'Hello, World!')
                    prompt('exit', 'login: ')
                    login('root')
                    expect('pkg verify', 'sample 2 OK')
                    expect('pkg remove sample', 'removed sample')
                    expect('sample', 'not found')
                prompt('sync')
                print(f'PASS {device} reboot and persistent login', flush=True)
                return
            prompt('user', 'Password: ')
            check('Login incorrect' in prompt('wrong-test', 'login: ', echoed=False), 'bad login accepted')
            login('user')
            if hyprland_only:
                if hyprland_graphics:
                    hyprland_session(prompt, expect, qmp, output, hyprland_graphics)
                elif aquamarine_only:
                    aquamarine_output(prompt, expect)
                else:
                    hyprland_runtime(prompt, expect)
                prompt('exit', 'login: ')
                login('root')
                poweroff()
                return
            if drm_only:
                expect('drm-abi', 'drm ABI denied unprivileged PCI')
                # The same set-ID executable must elevate outside drm-run.
                ids = prompt('/usr/bin/id')
                check('euid=0(root)' in ids and 'egid=0(root)' in ids, ids)
                prompt('exit', 'login: ')
                login('root')
                out = prompt('drm-abi', expected_fault=(
                    rb'Linux signal=11 /usr/bin/drm-abi rip=[0-9a-f]+ address=[0-9a-f]+ error=7'))
                check('drm ABI PASS MMIO and MSI, drop, storm, SIGKILL, SIGSEGV and restart' in out, out)
                expect('echo $?', '0\n')
                out = prompt('drm-run user /usr/bin/id')
                check('uid=1000(user) gid=1000(user)' in out and 'euid=' not in out and 'egid=' not in out, out)
                expect('echo $?', '0\n')
                for _ in range(2):
                    result = prompt('drm-run user /usr/bin/drm-demo')
                    check('XRGB8888 uid=1000' in result, result)
                    expect('echo $?', '0\n')
                w, h, pixels = screenshot(qmp, output, 'drm-scanout')
                check(f'{w}x{h} XRGB8888' in result, result)
                # The shell can draw a few lines over the frame after the demo exits.
                for x, rgb in ((0, '174873'), (w // 2, '36c9a1')):
                    row = bytes.fromhex(rgb) * (w // 2)
                    matches = sum(pixels.startswith(row, 3 * (y * w + x)) for y in range(h))
                    check(matches >= h * 0.8, (rgb, matches, h))
                poweroff()
                print('PASS Stage4 PCI drop, MSI coalescing, crash recovery, DRM IPC and VGA pixels', flush=True)
                return
            if wayland_only:
                desktop(prompt, qmp, output, gpu)
                prompt('exit', 'login: ')
                login('root')
                poweroff()
                return
            expect('id', 'uid=1000(user) gid=1000(user)')
            expect('pwd', '/home/user')
            if not usb:
                linux_tools(expect)
            expect('initctl status', 'AkaOS init PID 1')
            expect('initctl reload', 'request failed')
            expect('poweroff', 'root privileges required')
            expect('cat /proc/cmdline', f'init=/sbin/init root=/dev/{device}\n')
            expect('cat /proc/mounts', '/dev/' + device + ' / ext2 rw')
            expect('input', 'USBKeyboards: 1')
            expect('cat /etc/shadow', 'cannot open')
            expect('echo denied > /etc/passwd', 'cannot open')
            expect('echo denied > /root/private', 'cannot open')
            prompt('echo ' + device + ' > reboot.txt')
            expect('cat reboot.txt', device + '\n')
            if upgrade_only:
                expect('cat /root/upgrade-kept', 'cannot open')
                prompt('exit', 'login: ')
                login('root')
                expect('cat /root/upgrade-kept', 'keep user files')
                expect('initctl status', '/usr/bin/login')
                prompt('exit', 'login: ')
                login('root')
                prompt('sync')
                poweroff()
                print('PASS upgraded root boots PID 1, keeps files, logs in, respawns and powers off', flush=True)
                return
            expect('net', 'Driver: ' + nic + '\nLink: up\nAddress: 10.0.2.')
            expect('net ping 10.0.2.2', 'Reply from 10.0.2.2')
            print(f'PASS {device} + USB HID, {nic} DHCP/ICMP and file permissions', flush=True)
            if usb:
                prompt('exit', 'login: ')
                login('root')
                accounts(prompt, expect)
                prompt('exit', 'login: ')
                login('user')
            if not usb:
                expect('stage2 munmap', '64-bit munmap lengths and bounds OK')
                print('PASS native 64-bit munmap lengths and bounds', flush=True)
                prompt('tone 440')
                expect('echo $?', '0\n')
                desktop(prompt, qmp, output, gpu)
                prompt('exit', 'login: ')
                login('root')
                status = prompt('initctl status')
                check('AkaOS init PID 1' in status and '/usr/bin/login' in status, status)
                expect('initctl reload', '')
                expect('whoami', 'root\n')
                accounts(prompt, expect)
                port = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                port.connect(str(modem_path))
                worker = threading.Thread(target=modem, args=(port, errors), daemon=True)
                worker.start()
                check('+CWLAP:' in prompt('wlan scan'), 'ESP-AT scan failed')
                prompt('wifi join lab', 'Wi-Fi password: ')
                check('wifi: OK' in prompt('demo-only'), 'ESP-AT join failed')
                expect('wifi status', '192.0.2.7')
                expect('wifi get test.local', 'hello radio')
                expect('wifi leave', 'wifi: OK')
                check(not errors, errors)
                print('PASS ESP-AT protocol against a COM2 test peer (no radio)', flush=True)
                for version, op in ((1, 'install'), (2, 'upgrade')):
                    path = '/tmp/pkg' + str(version)
                    prompt(f'pkg build sample {version} /usr/bin/hello {path}')
                    expect('pkg ' + op + ' ' + path, 'installed sample ' + str(version))
                expect('pkg upgrade /tmp/pkg1', 'newer version')
                expect('pkg list', 'sample 2 /opt/bin/sample')
                expect('sample', 'Hello, World!')
                print('PASS local package build, install, upgrade and downgrade rejection', flush=True)
            expect('mkdir -p /tmp/tools/sub', '')
            prompt('echo hello > /tmp/tools/a')
            prompt('echo world > /tmp/tools/b')
            expect('sed s/hello/HELLO/ /tmp/tools/a', 'HELLO\n')
            expect('awk \'{print $1}\' /tmp/tools/b', 'world\n')
            expect('diff /tmp/tools/a /tmp/tools/b', '1c1\n< hello\n---\n> world\n')
            expect('md5sum /tmp/tools/a', 'b1946ac92492d2347c6235b4d2611184  /tmp/tools/a\n')
            expect('tar -cf /tmp/tools/a.tar -C /tmp/tools a', '')
            expect('tar -tf /tmp/tools/a.tar', 'a\n')
            expect('gzip -c /tmp/tools/a | gzip -dc', 'hello\n')
            expect('chmod 600 /tmp/tools/a', '')
            expect('stat -c %a /tmp/tools/a', '600\n')
            expect('ls /tmp/tools/a', '/tmp/tools/a\n')
            expect('ls -d /tmp/tools/sub', '/tmp/tools/sub\n')
            prompt('sync')
        finally:
            if qmp:
                qmp.close()
            proc.terminate()
            try:
                proc.wait(timeout=8)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
        if not usb:
            # QEMU's WAV backend may leave RIFF lengths at zero on SIGTERM.
            wav = audio.read_bytes()
            check(wav[:4] == b'RIFF' and wav[36:40] == b'data', 'missing PCM')
            check(struct.unpack_from('<HH', wav, 20) == (1, 2), 'expected stereo PCM')
            samples = array.array('h', wav[44:])[::2]
            cycles = sum(prev <= 0 < cur for prev, cur in zip(samples, samples[1:]))
            check(210 <= cycles <= 230 and max(samples) > 1000, f'bad 440 Hz waveform {cycles}')
            print(f'PASS AC97 captured {cycles} cycles in requested half-second tone', flush=True)


def legacy_root(build, disk):
    """Reproduce the pre-init persistent layout and verify a data-preserving upgrade."""
    shutil.copyfile(build / 'seed.img', disk)
    sentinel = disk.parent / 'kept'
    sentinel.write_text('keep user files\n')
    runtime_files = []
    manifests = []
    for runtime in ('login', 'wayland', 'apps', 'shells'):
        manifests.append(f'etc/{runtime}.files')
        paths = subprocess.check_output(
            ['debugfs', '-R', f'cat /{manifests[-1]}', build / 'seed.img'],
            stderr=subprocess.DEVNULL).decode().splitlines()
        if runtime == 'login':
            headers = subprocess.check_output(['readelf', '-l', build / 'login'], text=True)
            interpreter = re.search(r'Requesting program interpreter: (/\S+)\]', headers).group(1)
            check(interpreter.lstrip('/') in paths, 'login runtime omits its ELF interpreter')
        if runtime == 'shells':
            check({'bin/bash', 'bin/zsh', 'bin/fish'}.issubset(paths), 'shell runtime omits binaries')
        runtime_files.extend(paths)
    runtime_files = list(dict.fromkeys(runtime_files))
    debugfs(disk, [*(f'rm /{path}' for path in dict.fromkeys(
                    ('sbin/init', 'sbin/initctl', 'etc/inittab', 'etc/rcS', 'etc/rc.shutdown',
                     'bin/sh', 'usr/bin/login', 'usr/bin/useradd', 'usr/bin/userdel',
                     'usr/bin/passwd', 'usr/bin/su', 'usr/bin/sudo', 'usr/bin/groups',
                     'usr/bin/desktop', 'usr/bin/wayland_client', 'usr/bin/wltest',
                     *manifests, *runtime_files))),
                   f'write "{sentinel}" /root/upgrade-kept',
                   f'write "{sentinel}" /root/.zshrc',
                   f'write "{sentinel}" /bin/sh', f'write "{sentinel}" /usr/bin/login'])
    subprocess.run(['e2label', disk, 'ANTIGRAVITY'], check=True)
    def digest(path):
        with path.open('rb') as stream:
            return hashlib.file_digest(stream, 'sha256').digest()
    before = digest(disk)
    protected = ('etc/passwd', 'etc/group', 'etc/profile', 'etc/sudoers',
                 'etc/first-boot', 'root/upgrade-kept', 'root/.zshrc')
    def read(path):
        return subprocess.check_output(['debugfs', '-R', f'cat /{path}', disk], stderr=subprocess.DEVNULL)
    contents = {path: read(path) for path in protected}
    command = ['python3', '-B', 'tools/mk_efi_image.py', 'persistent', '--upgrade-init',
               '--rootfs', build / 'seed.img', '--output', disk]
    with disk.open('r+b') as busy:
        fcntl.lockf(busy, fcntl.LOCK_EX | fcntl.LOCK_NB)
        blocked = subprocess.run(command, capture_output=True, cwd=REPO)
        check(blocked.returncode != 0 and b'disk is in use' in blocked.stderr,
              'upgrade modified a locked disk')
    check(digest(disk) == before, 'locked upgrade changed disk')
    subprocess.run(command, check=True, cwd=REPO)
    backup = disk.with_name(disk.name + '.pre-init.bak')
    check(digest(backup) == before, 'upgrade backup differs from original')
    check(contents == {path: read(path) for path in protected}, 'upgrade changed user data or account config')
    check(boot_entries(disk)['sbin/init'] == (0o100755, 0, 0), 'init ownership or permissions')
    for name in ('passwd', 'su', 'sudo'):
        check(boot_entries(disk)['usr/bin/' + name] == (0o104755, 0, 0), 'setuid installation')
    for name in ('useradd', 'userdel', 'groups'):
        check(boot_entries(disk)['usr/bin/' + name] == (0o100755, 0, 0), 'account command installation')
    runtime_paths = (*manifests, *runtime_files, 'usr/bin/desktop', 'usr/bin/wayland_client')
    with tempfile.TemporaryDirectory(dir=disk.parent) as dump_dir:
        dump_dir = Path(dump_dir).resolve()
        for image, prefix in ((build / 'seed.img', 'seed'), (disk, 'upgraded')):
            debugfs(image, [f'dump /{path} "{dump_dir / f"{prefix}-{i}"}"'
                            for i, path in enumerate(runtime_paths)], writable=False)
        for i, path in enumerate(runtime_paths):
            check((dump_dir / f'upgraded-{i}').read_bytes() == (dump_dir / f'seed-{i}').read_bytes(),
                  f'runtime was not upgraded at {path}')
    check(b'console::respawn:/usr/bin/login' in read('etc/inittab'), 'login is not supervised')
    updated = digest(disk)
    subprocess.run(command, check=True, cwd=REPO)
    check(digest(disk) == updated and not disk.with_name(disk.name + '.pre-init.1.bak').exists(),
          'unchanged upgrade rewrites disk or creates extra backup')
    # Keep local hooks, service definitions and shadow metadata on a later upgrade.
    config = disk.parent / 'local'
    config.write_text('# local config kept\n')
    debugfs(disk, ['rm /etc/rcS', f'write "{config}" /etc/rcS',
                   f'write "{config}" /etc/shadow', 'sif /etc/shadow mode 0100600',
                   'rm /sbin/init'])
    protected = (*protected, 'etc/inittab', 'etc/rcS', 'etc/shadow')
    contents = {path: read(path) for path in protected}
    shadow = boot_entries(disk)['etc/shadow']
    subprocess.run(command, check=True, cwd=REPO)
    check(contents == {path: read(path) for path in protected}, 'upgrade replaced local config or shadow')
    check(boot_entries(disk)['etc/shadow'] == shadow, 'upgrade changed shadow permissions')
    debugfs(disk, ['rm /etc/shadow'])  # Enroll test accounts in the disposable guest.
    subprocess.run(['e2fsck', '-fn', disk], check=True)
    print('PASS legacy root upgrade, runtimes, original backup, account/config/file preservation and idempotence', flush=True)


def install_probes(build, disk, names):
    for name in names:
        debugfs(disk, [f'write "{build / name}" /usr/bin/{name}',
                       f'sif /usr/bin/{name} mode 0100755',
                       f'sif /usr/bin/{name} uid 0', f'sif /usr/bin/{name} gid 0'])


def credential_probe(build, disk):
    install_probes(build, disk, ('credentials', 'wayland-abi', 'apps-abi'))


def single_usb_image(build, output, directory):
    """Boot the actual runusb layout on a writable copy with no second disk."""
    disk = directory / 'usb.img'
    shutil.copyfile(build / 'akaos-stage4-usb.img', disk)
    seed = build / 'seed.img'
    extracted = directory / 'usb-root.img'
    for restart in (False, True):
        if restart:
            # A physical USB drive is generally larger than the distributed image.
            with disk.open('r+b') as image:
                image.truncate(512 * 1024 * 1024)
            subprocess.run(['sgdisk', '--move-second-header', disk], check=True)
        table = json.loads(subprocess.check_output(['sfdisk', '--json', disk]))['partitiontable']
        esp, root = table['partitions']
        check(table['label'] == 'gpt' and table['sectorsize'] == 512 and esp['name'] == 'AkaOSESP'
              and root['name'] == 'AkaOSRoot' and root['size'] * 512 == seed.stat().st_size, table)
        start = root['start'] * 512
        end = start + root['size'] * 512

        def outside_root():
            with disk.open('rb') as image:
                digest = hashlib.sha256(image.read(start))
                image.seek(end)
                for block in iter(lambda: image.read(1024 * 1024), b''):
                    digest.update(block)
            return digest.digest()

        before = outside_root()
        boot(build, output, disk, 'usb0', restart, None, single_usb=True)
        check(outside_root() == before, 'USB write escaped the ext2 partition')
        subprocess.run(['sgdisk', '--verify', disk], check=True)
        with disk.open('rb') as image, extracted.open('wb') as fs:
            image.seek(start)
            while image.tell() < end:
                data = image.read(min(1024 * 1024, end - image.tell()))
                check(data, 'truncated USB root partition')
                fs.write(data)
        subprocess.run(['e2fsck', '-fn', extracted], check=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('build', type=Path)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument('--gpu', type=Path, help='require VirGL via the specified DRM render node')
    modes.add_argument('--upgrade-only', action='store_true', help='exercise persistent init migration and boot')
    modes.add_argument('--usb-image-only', action='store_true', help='boot the standalone runusb image twice')
    modes.add_argument('--drm-only', action='store_true', help='check user-mode PCI, MSI and DRM scanout')
    modes.add_argument('--wayland-only', action='store_true', help='exercise native and Linux Wayland clients')
    modes.add_argument('--hyprland-only', action='store_true', help='check Hyprland, event descriptors and EGL')
    parser.add_argument('--aquamarine-lib', type=Path, help='exercise this patched Aquamarine library in the guest')
    parser.add_argument('--hyprland-graphics', nargs='?', const='nested', choices=('nested', 'direct', 'kitty'),
                        help='exercise the patched Hyprland session in QEMU (default: nested)')
    args = parser.parse_args()
    if args.aquamarine_lib and not args.hyprland_only:
        parser.error('--aquamarine-lib requires --hyprland-only')
    if args.hyprland_graphics and (not args.hyprland_only or args.aquamarine_lib):
        parser.error('--hyprland-graphics requires --hyprland-only without --aquamarine-lib')
    build = args.build.resolve()
    seed = build / ('hyprland-shm.img' if args.hyprland_graphics else
                    'hyprland.img' if args.hyprland_only else 'seed.img')
    check_seed_permissions(seed)
    output = build / ('test-kitty' if args.hyprland_graphics == 'kitty' else
                      'test-hyprland-direct' if args.hyprland_graphics == 'direct' else
                      'test-hyprland-shm' if args.hyprland_graphics else
                      'test-aquamarine' if args.aquamarine_lib else 'test-hyprland' if args.hyprland_only else
                      'test-drm' if args.drm_only else 'test-gl' if args.gpu else
                      'test-wayland' if args.wayland_only else 'test')
    output.mkdir(exist_ok=True)
    # Keep the 768 MiB disposable Hyprland root off tmpfs alongside QEMU.
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        disk = Path(tmp) / 'root.img'
        if args.hyprland_only:
            subprocess.run(['cp', '--reflink=auto', seed, disk], check=True)
            if args.aquamarine_lib:
                install_probes(build, disk, ('aquamarine-shm',))
                debugfs(disk, ['mkdir /opt/aq-test',
                               f'write "{args.aquamarine_lib.resolve()}" /opt/aq-test/libaquamarine.so.15'])
            elif args.hyprland_graphics:
                install_probes(build, disk, ('wayland-abi',))
                if args.hyprland_graphics == 'kitty':
                    install_probes(build, disk, ('pty-abi',))
                observer = Path(tmp) / 'hyprland-observer'
                observer.write_text(HYPRLAND_OBSERVER)
                debugfs(disk, [f'write "{observer}" /tmp/hyprland-observer'])
            else:
                install_probes(build, disk, ('wayland-event-abi', 'egl-abi'))
            try:
                boot(build, output, disk, 'nvme0n1', False, None,
                     hyprland_only=True, aquamarine_only=bool(args.aquamarine_lib),
                     hyprland_graphics=args.hyprland_graphics)
            finally:
                if args.hyprland_graphics:
                    extra = ('tasks.log', 'outer.log') if args.hyprland_graphics == 'direct' else ('desktop.log',)
                    if args.hyprland_graphics == 'kitty':
                        extra = ('tasks.log', 'clients.log')
                    for name in ('hyprland.log', 'demo.log', 'globals.log', 'hyprctl.log', 'observer.log', *extra):
                        directory = '/tmp/h-1000' if name in ('desktop.log', 'hyprland.log', 'demo.log') else '/home/user'
                        with (output / name).open('wb') as log:
                            subprocess.run(['debugfs', '-R', f'cat {directory}/{name}', disk],
                                           stdout=log, stderr=subprocess.DEVNULL)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
            return
        if args.drm_only:
            shutil.copyfile(seed, disk)
            install_probes(build, disk, ('drm-abi',))
            # Exercise a real set-ID exec only on this disposable copy.
            debugfs(disk, ['sif /usr/bin/id mode 0106755'])
            boot(build, output, disk, 'nvme0n1', False, None, drm_only=True)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
            return
        if args.wayland_only:
            shutil.copyfile(build / 'seed.img', disk)
            credential_probe(build, disk)
            boot(build, output, disk, 'nvme0n1', False, None, wayland_only=True)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
            return
        if args.upgrade_only:
            legacy_root(build, disk)
            boot(build, output, disk, 'nvme0n1', False, None, upgrade_only=True)
            subprocess.run(['e2fsck', '-fn', disk], check=True)
            return
        if not args.gpu:
            single_usb_image(build, output, Path(tmp))
            if args.usb_image_only:
                return
        for device in ('nvme0n1', 'usb0'):
            if device == 'nvme0n1':
                legacy_root(build, disk)
            else:
                shutil.copyfile(build / 'seed.img', disk)
            credential_probe(build, disk)
            for restart in (False, True):
                boot(build, output, disk, device, restart, args.gpu if not restart and device != 'usb0' else None)
                subprocess.run(['e2fsck', '-fn', disk], check=True)


if __name__ == '__main__':
    main()
