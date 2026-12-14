set pagination off
file "/home/wuzhu/os/build/my_kernel.bin"
set architecture i386:x86-64
target remote /tmp/antigravity-pic-9yem8kup/gdb.sock
hbreak *_start
continue
delete breakpoints
set $saved_pc = $pc
dump binary memory /tmp/antigravity-pic-9yem8kup/scratch.bin 0x70000 0x70014
set {unsigned char[20]}0x70000 = {199,5,80,3,224,254,0,7,1,0,199,5,128,0,224,254,240,0,0,0}
hbreak *0x70014
set $pc = 0x70000
continue
delete breakpoints
set $pc = $saved_pc
restore /tmp/antigravity-pic-9yem8kup/scratch.bin binary 0x70000
monitor info lapic
hbreak *apic_prepare_pic_mode
continue
delete breakpoints
set $saved_return = *(unsigned int*)$rsp
set $rsp = $rsp + 4
set $pc = $saved_return
detach
quit
