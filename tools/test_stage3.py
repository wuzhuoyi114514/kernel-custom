#!/usr/bin/env python3
"""Run unmodified Linux programs under the native kernel on a disposable root."""
import argparse
import os
from pathlib import Path
import select
import shutil
import subprocess
import tempfile
import time

from test_uefi_boot import REPO


def check(condition, message):
    if not condition:
        raise RuntimeError(message)


def run(image, root, cpus, log):
    command = [
        'qemu-system-x86_64', '-machine', 'q35', '-cpu', 'max', '-m', '512', '-smp', str(cpus),
        '-accel', 'tcg,thread=multi', '-display', 'none', '-no-reboot', '-monitor', 'none',
        '-serial', 'stdio', '-global', 'q35-pcihost.pci-hole64-size=0',
        '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
        '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
        '-drive', 'if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd',
        '-drive', f'if=ide,index=0,format=raw,file={root}',
        '-drive', f'if=none,id=usbboot,format=raw,snapshot=on,file={image}',
        '-device', 'qemu-xhci,id=xhci', '-device', 'usb-storage,bus=xhci.0,drive=usbboot,bootindex=1',
    ]
    proc = subprocess.Popen(command, cwd=REPO, stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def prompt(line=None, timeout=90, suffix=b'$ '):
        if line:
            proc.stdin.write((line + '\n').encode())
            proc.stdin.flush()
        end = time.monotonic() + timeout
        data = b''
        # The assignment setting PS1 also contains the prompt in the echoed
        # command. Wait for the complete echo before recognizing the suffix.
        while not data.endswith(suffix) or (line and b'\n' not in data):
            check(time.monotonic() < end, f'timeout after {line!r}, {data[-500:]!r}')
            if not select.select([proc.stdout], [], [], 0.5)[0]:
                continue
            chunk = os.read(proc.stdout.fileno(), 4096)
            check(chunk, f'QEMU stopped after {line!r}, {data[-500:]!r}')
            log.write(chunk)
            log.flush()
            data += chunk
            for fail in (b'PANIC', b'kernel exception', b'user exception=', b'Linux signal=', b'stage3 FAIL'):
                check(fail not in data, f'failure after {line!r}, {data[-500:]!r}')
        output = data.decode(errors='replace').replace('\r', '')[:-len(suffix)]
        if line:
            check(output.startswith(line + '\n'), output)
            output = output[len(line) + 1:]
        return output

    def execute(line, expected=None, timeout=90):
        output = prompt(line, timeout)
        check(prompt('echo $?') == '0\n', f'nonzero exit for {line!r}, {output!r}')
        if expected is not None:
            check(output == expected, f'{line!r} returned {output!r}')
        return output

    try:
        boot = prompt()
        check('ext2 root SATA' in boot and f'SMP online={cpus} ' in boot, boot)
        for _ in range(2):
            probe = execute('stage3')
            for marker in ('ELF64:', 'signals:', 'pthread:', 'events:', 'stage3 PASS'):
                check(marker in probe, probe)
        print(f'PASS Linux ELF64, signal, pthread/futex and poll/select/epoll on {cpus} CPU(s)', flush=True)
        if cpus == 1:
            execute('sync', '')
            return
        check('GNU bash' in execute('bash --version'), 'Bash unavailable')
        prompt("PS1='ag-bash> ' bash --norc --noprofile", suffix=b'ag-bash> ')
        check(prompt('echo interactive', suffix=b'ag-bash> ') == 'interactive\n', 'Bash input')
        check(prompt('exit') == 'exit\n', 'return to native shell')
        check('GNU coreutils' in execute('/usr/bin/ls --version'), 'GNU ls unavailable')
        execute('/usr/bin/ls -1 /root', 'demo.py\nhello.c\n')
        execute('mkdir -p /tmp/guntools/sub', '')
        execute("bash -c 'echo hello > /tmp/guntools/a; echo world > /tmp/guntools/b'", '')
        execute('/usr/bin/sed s/hello/HELLO/ /tmp/guntools/a', 'HELLO\n')
        execute("/usr/bin/awk '{print $1}' /tmp/guntools/b", 'world\n')
        execute("bash -c '/usr/bin/diff /tmp/guntools/a /tmp/guntools/b; test $? = 1'",
                '1c1\n< hello\n---\n> world\n')
        execute('/usr/bin/md5sum /tmp/guntools/a', 'b1946ac92492d2347c6235b4d2611184  /tmp/guntools/a\n')
        execute('/usr/bin/chmod 600 /tmp/guntools/a', '')
        execute('/usr/bin/stat -c %a /tmp/guntools/a', '600\n')
        execute('/usr/bin/chown 1000:1000 /tmp/guntools/a', '')
        execute('/usr/bin/stat -c %u:%g /tmp/guntools/a', '1000:1000\n')
        execute('/usr/bin/chown 0:0 /tmp/guntools/a', '')
        execute('/usr/bin/tar -cf /tmp/guntools/a.tar -C /tmp/guntools a', '')
        execute('/usr/bin/tar -tf /tmp/guntools/a.tar', 'a\n')
        execute('/usr/bin/gzip -c /tmp/guntools/a | /usr/bin/gzip -dc', 'hello\n')
        print('PASS GNU sed, awk, diff, md5sum, chmod/chown and tar/gzip', flush=True)
        execute(r"""bash -c 'printf "c\na\nb\n" | sort | head -2 > /tmp/sorted && /usr/bin/cat /tmp/sorted'""",
                'a\nb\n')
        execute('bash -c \'trap "echo USR1" USR1; kill -USR1 $$; echo $((6*7))\'', 'USR1\n42\n')
        print('PASS interactive GNU Bash, trap, pipeline, redirection, ls, sort, head and cat', flush=True)
        check('Python 3.' in execute('python3 --version'), 'Python unavailable')
        execute('python3 demo.py', '{"factorial": 5040}\n')
        execute('python3 -c \'import threading; t=threading.Thread(target=print,args=(123,)); t.start(); t.join()\'', '123\n')
        print('PASS Python script, json, math and threading', flush=True)
        check('gcc' in execute('gcc --version').lower(), 'GCC unavailable')
        execute('gcc hello.c -o /tmp/hello', '', timeout=180)
        execute('/tmp/hello', 'GCC result 42\n')
        execute('sync', '')
        print('PASS GCC compiled, assembled, linked and ran /tmp/hello in the guest', flush=True)
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait()


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--image', type=Path, required=True)
    parser.add_argument('--seed', type=Path, required=True)
    args = parser.parse_args()
    output = REPO / 'build/x86_64/tests/linux'
    output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=output) as tmp:
        disk = Path(tmp) / 'root.img'
        shutil.copyfile(args.seed, disk)
        for cpu_count in (1, 4):
            with (output / f'{cpu_count}cpu.log').open('wb') as stream:
                run(args.image.resolve(), disk, cpu_count, stream)
        subprocess.run(['e2fsck', '-fn', disk], check=True)
