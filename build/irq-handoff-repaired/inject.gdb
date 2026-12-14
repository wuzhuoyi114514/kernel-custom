set pagination off
file /home/wuzhu/os/build/my_kernel.bin
set architecture i386:x86-64
target remote /tmp/antigravity-irq-handoff-gdb.sock
hbreak *_start
continue
delete breakpoints
set $saved_pc = $pc
set {unsigned char[28]}0x70000 = {199,5,80,3,224,254,0,7,1,0,199,5,128,0,224,254,240,0,0,0,144,144,144,144,144,144,144,144}
set $pc = 0x70000
stepi 3
set $pc = $saved_pc
monitor info lapic
detach
quit
