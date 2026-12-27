#!/usr/bin/env python3
"""Exercise native PID 1 on disposable SATA roots. No existing disk is written."""
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import tempfile
import time
from test_uefi_boot import QMP, REPO
from mk_efi_image import run

OUT = REPO / 'build/init-test'

def check(value, message):
    if not value:
        raise RuntimeError(message)

class Guest:
    def __init__(self, image, disk, arch, name):
        self.temp = tempfile.TemporaryDirectory(dir=OUT)
        qmp_path = Path(self.temp.name) / 'qmp'
        self.arch = arch
        self.log = (OUT / (name + '.log')).open('wb')
        self.proc = subprocess.Popen([
            'qemu-system-x86_64', '-machine', 'q35,i8042=off', '-m', '512',
            '-smp', '1' if arch == 32 else '4', '-display', 'none', '-no-reboot',
            '-monitor', 'none', '-serial', 'stdio',
            '-global', 'q35-pcihost.pci-hole64-size=0',
            '-fw_cfg', 'name=opt/ovmf/X-PciMmio64Mb,string=0',
            '-qmp', f'unix:{qmp_path},server=on,wait=off',
            '-drive', 'if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd',
            '-drive', 'if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd',
            '-drive', f'if=ide,index=0,format=raw,file={disk}',
            '-drive', f'if=none,id=boot,format=raw,snapshot=on,file={image}',
            '-device', 'qemu-xhci,id=xhci',
            '-device', 'usb-storage,bus=xhci.0,drive=boot,bootindex=1',
            '-device', 'usb-kbd,bus=xhci.0',
        ], cwd=REPO, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.qmp = QMP(qmp_path, self.proc, time.monotonic()+60)
    def until(self, suffix=b'$ ', timeout=60):
        data=b''
        limit=time.monotonic()+timeout
        while suffix not in data.replace(b'\r',b''):
            check(time.monotonic()<limit, f'timeout waiting for {suffix!r}: {data[-2000:]!r}')
            if not select.select([self.proc.stdout],[],[],.2)[0]:
                continue
            chunk=os.read(self.proc.stdout.fileno(),16384)
            check(chunk, f'QEMU stopped: {data[-2000:]!r}')
            self.log.write(chunk);self.log.flush();data+=chunk
            check(not any(x in data for x in (b'PANIC',b'kernel exception',b'user exception=')),data[-2000:])
        return data.decode(errors='replace').replace('\r','')
    def send(self,line):
        if self.arch == 32:
            self.qmp.type_command(line)
        else:
            self.proc.stdin.write((line+'\n').encode());self.proc.stdin.flush()
    def command(self,line):
        self.send(line)
        return self.until()
    def status(self, needle):
        limit=time.monotonic()+30
        while time.monotonic()<limit:
            out=self.command('initctl status')
            if needle in out:
                return out
            time.sleep(.2)
        raise RuntimeError(out)
    def close(self):
        self.qmp.close()
        if self.proc.poll() is None:
            self.proc.terminate()
            try:self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired:self.proc.kill();self.proc.wait()
        self.log.close();self.temp.cleanup()

def prepare(arch, directory):
    disk=directory/'root.img'
    shutil.copyfile(REPO/('build/efi/rootfs.img' if arch==32 else 'build/x86_64/rootfs.img'),disk)
    config=directory/'inittab'
    config.write_text((REPO/'rootfs/etc/inittab').read_text()+
                      'flap::respawn:/usr/bin/init-missing\n'
                      'worker::once:/usr/bin/initprobe service\n')
    hook=directory/'rcS';hook.write_text('echo boot-hook > /tmp/init-boot\n')
    halt=directory/'halt';halt.write_text('echo shutdown-hook > /tmp/init-halt\nsync\n')
    cmds=directory/'debugfs.txt'
    cmds.write_text(f'rm /etc/inittab\nwrite {config} /etc/inittab\n'
                    f'rm /etc/rcS\nwrite {hook} /etc/rcS\n'
                    f'rm /etc/rc.shutdown\nwrite {halt} /etc/rc.shutdown\n'
                    f'write {OUT}/initprobe{arch}.elf /usr/bin/initprobe\n'
                    'set_inode_field /usr/bin/initprobe mode 0100755\n')
    run('debugfs','-w','-f',cmds,disk)
    if arch==32:
        run('e2label',disk,'ANTIGRAVITY') # Old labelled persistent roots still boot.
    image=directory/'boot.img'
    env={**os.environ,'EFI_CMDLINE':'init=/sbin/init root=/dev/sda'}
    subprocess.run(['python3','tools/mk_efi_image.py','efi','--output',image,'--esp-dir',directory/'esp',
        '--app','build/efi/BOOTX64.EFI','--kernel',
        'build/my_kernel.bin' if arch==32 else 'build/kernel64.bin','--rootfs',str(disk)], env=env, check=True)
    return image,disk

def exercise(arch):
    with tempfile.TemporaryDirectory(dir=OUT) as temp:
        image,disk=prepare(arch,Path(temp))
        g=Guest(image,disk,arch,str(arch))
        try:
            boot=g.until()
            check('AkaOS init started as PID 1' in boot,boot)
            check(re.search(r'Welcome to AkaOS 0\.1 (?:i386|x86_64)!\n',boot),boot)
            check('[  OK  ] Reached target Basic System.' in boot,boot)
            check(re.search(r'AkaOS boot completed in \d+\.\d{3}s\.\n',boot),boot)
            check('boot-hook' in g.command('cat /tmp/init-boot'),'sysinit hook')
            check(f'AkaOS 0.1 {"i386" if arch==32 else "x86_64"}' in g.command('uname -a'),'uname')
            status=g.status('/bin/sh')
            console=int(re.search(r'console (\d+) running',status)[1])
            check(console!=1,status)
            tasks=g.command('ps')
            check(re.search(r'\n1 (?:1 0 sleep|0 sleep)',tasks),tasks)
            check('adoption PASS' in g.command('initprobe'),'orphan probe')
            g.status('worker 0 done 0 0')
            g.command('initctl restart worker')
            g.status('worker 0 done 1 0')
            g.command('sync')
            adopted=[]
            for path in ('/tmp/init-live-pid','/tmp/init-zombie-pid','/tmp/init-service-child'):
                raw=subprocess.check_output(['debugfs','-R',f'cat {path}',str(disk)],stderr=subprocess.DEVNULL)
                check(len(raw)==4,(path,raw))
                adopted.append(int.from_bytes(raw,'little'))
            limit=time.monotonic()+5
            while True:
                tasks=g.command('ps')
                if not any(re.search(rf'\n{pid} ',tasks) for pid in adopted):
                    break
                check(time.monotonic()<limit,tasks)
                time.sleep(.15)
            check('request failed' not in g.command('initctl stop flap'),'stop request')
            g.status('flap 0 stopped')
            g.command('initctl start flap')
            status=g.status('flap 0 backoff')
            check(re.search(r'flap 0 backoff [1-9]\d* 127',status),status)
            # Stop the failing loop; its exponential backoff is verified, and
            # continued respawn logs would drown the serial console checks.
            g.command('initctl stop flap')
            g.status('flap 0 stopped')
            # Invalid reload retains the running console and the old services.
            g.command('echo invalid > /etc/inittab')
            g.command('initctl reload')
            status=g.status(f'console {console} running')
            check('flap ' in status,status)
            g.command("echo 'console::respawn:/bin/sh' > /etc/inittab")
            g.command("echo 'halt::shutdown:/bin/sh /etc/rc.shutdown' >> /etc/inittab")
            g.command('initctl reload')
            time.sleep(.3)
            status=g.status(f'console {console} running')
            check('flap ' not in status,status)
            # Exiting the interactive shell must leave PID 1 alive and respawn it.
            out=g.command('exit')
            check('Type help' in out,out)
            status=g.status('console ')
            check(int(re.search(r'console (\d+) running',status)[1])!=console,status)
            g.command('echo persisted > /tmp/init-persist')
            g.send('reboot')
            g.until(b'init: rebooting\n')
            check(g.proc.wait(timeout=20)==0,'real reboot did not terminate -no-reboot QEMU')
        finally:g.close()
        run('e2fsck','-fn',disk)
        g=Guest(image,disk,arch,str(arch)+'-restart')
        try:
            g.until()
            check('persisted\n' in g.command('cat /tmp/init-persist'),'reboot persistence')
            check('shutdown-hook\n' in g.command('cat /tmp/init-halt'),'shutdown hook')
            g.send('poweroff');g.until(b'init: powering off\n')
            check(g.proc.wait(timeout=20)==0,'poweroff did not stop QEMU')
        finally:g.close()
        run('e2fsck','-fn',disk)
        print(f'PASS init {arch}: PID 1, adoption, respawn, reload, backoff, hooks, reboot, poweroff and fsck',flush=True)

if __name__=='__main__':
    OUT.mkdir(parents=True,exist_ok=True)
    for arch in (32,64):exercise(arch)
