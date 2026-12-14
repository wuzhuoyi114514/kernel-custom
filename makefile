# 编译器和链接器设置
CC = gcc
LD = ld
AS = nasm

# 编译参数：强制生成 32 位、禁用所有标准库和浮点运算
# -MMD -MP 生成头文件依赖（.d），否则改头文件不会触发重编
CFLAGS = -m32 -ffreestanding -O2 -Wall -Wextra -Werror=implicit-function-declaration -fno-pie -fno-stack-protector -mno-sse -mno-sse2 -Iinclude -fno-asynchronous-unwind-tables -fno-unwind-tables -D__KERNEL__ -DLOG_LEVEL=2 -MMD -MP
# Debug build: make debug for -Og -DLOG_LEVEL=3 -DDEBUG
DEBUG_CFLAGS = -m32 -ffreestanding -Og -Wall -Wextra -Werror=implicit-function-declaration -fno-pie -fno-stack-protector -mno-sse -mno-sse2 -Iinclude -fno-asynchronous-unwind-tables -fno-unwind-tables -D__KERNEL__ -DLOG_LEVEL=3 -DDEBUG -MMD -MP

# 链接参数：输出为 32 位 ELF，禁用标准库链接
LDFLAGS = -m elf_i386 -nostdlib

BUILD_DIR = build

# 目标文件
OBJ = $(BUILD_DIR)/boot.o $(BUILD_DIR)/kernel.o $(BUILD_DIR)/kernel/task.o $(BUILD_DIR)/kernel/fd.o $(BUILD_DIR)/kernel/pipe.o $(BUILD_DIR)/kernel/dmesg.o $(BUILD_DIR)/kernel/console.o $(BUILD_DIR)/arch/cpuid.o $(BUILD_DIR)/arch/apic.o $(BUILD_DIR)/arch/acpi.o $(BUILD_DIR)/arch/pci.o $(BUILD_DIR)/arch/ahci.o $(BUILD_DIR)/arch/rtc.o $(BUILD_DIR)/arch/hpet.o $(BUILD_DIR)/arch/usb.o $(BUILD_DIR)/arch/uhci.o $(BUILD_DIR)/arch/xhci.o $(BUILD_DIR)/arch/usb_hid.o $(BUILD_DIR)/arch/ata.o $(BUILD_DIR)/arch/debug_printf.o $(BUILD_DIR)/arch/disk.o $(BUILD_DIR)/arch/elf.o $(BUILD_DIR)/arch/fb.o $(BUILD_DIR)/arch/ext2_cat.o $(BUILD_DIR)/arch/ext2_cd.o $(BUILD_DIR)/arch/ext2_lookup.o $(BUILD_DIR)/arch/ext2_ls.o $(BUILD_DIR)/arch/gdt_flush.o $(BUILD_DIR)/arch/idt.o $(BUILD_DIR)/arch/io.o $(BUILD_DIR)/arch/keyboard.o $(BUILD_DIR)/arch/load.o $(BUILD_DIR)/arch/memory.o $(BUILD_DIR)/arch/panic.o $(BUILD_DIR)/arch/path.o $(BUILD_DIR)/arch/serial.o $(BUILD_DIR)/arch/string.o $(BUILD_DIR)/arch/vga.o $(BUILD_DIR)/fs/disk_io.o $(BUILD_DIR)/fs/inode.o $(BUILD_DIR)/fs/vfs.o $(BUILD_DIR)/fs/mount.o $(BUILD_DIR)/fs/ramfs.o $(BUILD_DIR)/fs/exec_elf.o $(BUILD_DIR)/fs/devfs.o $(BUILD_DIR)/fs/vdir.o $(BUILD_DIR)/fs/ext2_write.o $(BUILD_DIR)/fs/buffer.o $(BUILD_DIR)/arch/fbcon.o $(BUILD_DIR)/arch/tty.o $(BUILD_DIR)/arch/window.o $(BUILD_DIR)/arch/mouse.o $(BUILD_DIR)/kernel/auto_user.o

OBJ += $(BUILD_DIR)/fs/procfs.o $(BUILD_DIR)/arch/acpi_aml.o
OBJ += $(BUILD_DIR)/src/kernel/local_socket.o $(BUILD_DIR)/src/kernel/shared_file.o
OBJ += $(BUILD_DIR)/src/kernel/linux32.o
NET_OBJ = $(addprefix $(BUILD_DIR)/,arch/e1000.o net/ipv4.o net/dhcp.o net/socket.o net/tcp.o src/kernel/inet.o)
OBJ += $(NET_OBJ)
$(NET_OBJ): CFLAGS += -Werror=frame-larger-than=512

$(BUILD_DIR)/kernel/task.o: src/kernel/task.c | $(BUILD_DIR)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel/fd.o: src/kernel/fd.c | $(BUILD_DIR)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel/pipe.o: src/kernel/pipe.c | $(BUILD_DIR)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel/dmesg.o: kernel/dmesg.c | $(BUILD_DIR)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel/console.o: kernel/console.c | $(BUILD_DIR)
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

all: $(BUILD_DIR)/my_kernel.bin

.PHONY: all debug iso efi efi64 test-uefi test-acpi test-acpi-aml test-usb test-usb-hid test-input test-fbcon test-shell-edit test-kernel-shell test-xhci test-proc test-procfs test-serial test-scroll run runreal runuefi runuefi64 runusb runbios runiso kernel64 user user-install clean FORCE

# make debug 用 DEBUG_CFLAGS 覆盖 CFLAGS。因为 CFLAGS 变了不会自动让
# .o 过期，所以用 .flags 戳子记录当前编译参数，参数一变就全部重编。
debug: CFLAGS = $(DEBUG_CFLAGS)
debug: all

ISO_DIR=iso
ISO_NAME=antigravity.iso 
iso: $(BUILD_DIR)/my_kernel.bin
	mkdir -p $(ISO_DIR)/boot/grub
	cp $(BUILD_DIR)/my_kernel.bin $(ISO_DIR)/boot/kernel.bin
	printf '%s\n' \
		'set timeout=1' \
		'' \
		'insmod all_video' \
		'insmod efi_gop' \
		'insmod efi_uga' \
		'' \
		'set gfxmode=1024x768x32' \
		'set gfxpayload=keep' \
		'' \
		'menuentry "Antigravity OS" {' \
		"    multiboot2 /boot/kernel.bin init=$(init)" \
		'    boot' \
		'}' > $(ISO_DIR)/boot/grub/grub.cfg
	grub-mkrescue -o $(ISO_NAME) $(ISO_DIR)

# UEFI shim
EFI_DIR=esp
EFI_NAME=antigravity-efi.img
EFI_BUILD_DIR=$(BUILD_DIR)/efi
EFI_APP=$(EFI_BUILD_DIR)/BOOTX64.EFI

EFI_CFLAGS = -target x86_64-w64-windows-gnu -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone -O2 -Wall -Wextra

# cmdline.txt remains an optional project-local default; an explicit CMDLINE wins.
CMDLINE ?= $(if $(wildcard cmdline.txt),$(file <cmdline.txt),init=/sh.elf)
export EFI_CMDLINE = $(CMDLINE)

$(EFI_BUILD_DIR)/shim.obj: efi/shim.c | $(EFI_BUILD_DIR)
	clang $(EFI_CFLAGS) -fshort-wchar -c $< -o $@

$(EFI_BUILD_DIR)/shim_switch.obj: efi/shim_switch.asm | $(EFI_BUILD_DIR)
	$(AS) -f win64 $< -o $@

$(EFI_APP): $(EFI_BUILD_DIR)/shim.obj $(EFI_BUILD_DIR)/shim_switch.obj
	# The shim copies a position-independent transition trampoline to low RAM.
	# The preferred base is a placement hint; firmware relocation is supported.
	lld-link /nologo /subsystem:efi_application /entry:efi_main /nodefaultlib /machine:x64 /base:0x10000000 /out:$@ $^

# The firmware loads this rootfs before ExitBootServices, so a single boot USB
# can reach userland even when the kernel has no driver for its storage bus.
EFI_ROOTFS = $(EFI_BUILD_DIR)/rootfs.img
efi: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(EFI_ROOTFS)
	python3 tools/mk_efi_image.py efi --output $(EFI_NAME) --esp-dir $(EFI_DIR) \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(EFI_ROOTFS)

# USB-only boot and shell input, both below and above the 4 GiB RAM boundary.
test-uefi: efi
	python3 tools/test_uefi_boot.py

.PHONY: test-wayland
test-wayland: efi
	python3 tools/test_uefi_boot.py --wayland --memory 256 --output-dir build/wayland

test-acpi-aml:
	python3 tools/test_acpi_aml.py

test-acpi: efi test-acpi-aml
	python3 tools/test_uefi_boot.py --acpi --memory 256

test-usb-hid:
	python3 tools/test_usb_hid.py

test-input:
	python3 tools/test_input.py

test-fbcon:
	python3 tools/test_fbcon.py

test-shell-edit:
	python3 tools/test_shell_edit.py

test-kernel-shell: efi
	python3 tools/test_kernel_shell.py
	python3 tools/test_kernel_shell.py --ps2

test-serial:
	python3 tools/test_serial.py

test-scroll: efi
	python3 tools/test_console_scroll.py

test-xhci:
	python3 tools/test_xhci.py

test-proc: efi
	python3 tools/test_uefi_boot.py --sysinfo --memory 256
	python3 tools/test_uefi_boot.py --sysinfo --ps2 --memory 256

test-procfs:
	python3 tools/test_procfs.py

test-usb: efi test-usb-hid test-input test-xhci
	python3 tools/test_uefi_boot.py --usb-input
	python3 tools/test_uefi_boot.py --usb-input --usb-hub --usb-hub-depth 2 --memory 256

# Native x86-64 bring-up image. The existing 32-bit kernel remains available
# through `make efi`; this target boots kernel64.bin directly in UEFI long mode.
KERNEL64_CFLAGS = -m64 -mcmodel=small -mno-red-zone -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -O2 -Wall -Wextra
$(BUILD_DIR)/kernel64.o: kernel64/boot.c | $(BUILD_DIR)
	$(CC) $(KERNEL64_CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel64.bin: $(BUILD_DIR)/kernel64.o linker64.ld
	$(LD) -m elf_x86_64 -nostdlib -z max-page-size=0x1000 -T linker64.ld -o $@ $(BUILD_DIR)/kernel64.o

kernel64: $(BUILD_DIR)/kernel64.bin

EFI64_NAME = antigravity64-efi.img
EFI64_DIR = esp64
efi64: $(BUILD_DIR)/kernel64.bin $(EFI_APP)
	python3 tools/mk_efi_image.py efi --output $(EFI64_NAME) --esp-dir $(EFI64_DIR) \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin

# 真机 USB 启动：把 antigravity-efi.img 写到 USB 设备。
# 用法：make runusb DEVICE=/dev/sdX
# 设备必须是整块磁盘，且所有分区均已卸载；写入会覆盖目标盘。
# 固件使用 UEFI 模式，关闭 Secure Boot。
runusb: efi
	@test -n "$(DEVICE)" && test -b "$(DEVICE)" || \
		{ echo '用法：make runusb DEVICE=/dev/sdX（必须指定整块 USB 磁盘）'; exit 1; }
	@test "$$(lsblk -dnro TYPE "$(DEVICE)")" = disk || \
		{ echo 'DEVICE 必须是整块磁盘，不能是分区。'; exit 1; }
	@mounts=$$(lsblk -nro MOUNTPOINTS "$(DEVICE)") || exit 1; \
		test -z "$$(printf '%s' "$$mounts" | tr -d '[:space:]')" || \
		{ echo '目标磁盘或其分区仍在使用；请先卸载，再重试。'; exit 1; }
	@echo "  写入 $(EFI_NAME) 到 $(DEVICE)（覆盖目标盘）"
	sudo dd if=$(EFI_NAME) of="$(DEVICE)" bs=1M conv=fsync status=progress
	@echo "  完成。在目标机的固件启动菜单中选择该 USB 的 UEFI 启动项。"

# The image contains its own rootfs; no second disk is needed.
$(BUILD_DIR)/OVMF_VARS.4m.fd: ovmf/OVMF_VARS.4m.fd | $(BUILD_DIR)
	cp $< $@

E1000_NIC = -nic user,model=e1000,ipv6=off
QEMU_NIC ?= $(if $(filter net=dhcp,$(CMDLINE)),$(E1000_NIC))
runuefi: efi $(BUILD_DIR)/OVMF_VARS.4m.fd
	qemu-system-x86_64 -m 256 $(QEMU_NIC) -drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd -drive if=pflash,format=raw,file=$(BUILD_DIR)/OVMF_VARS.4m.fd -drive if=ide,index=0,format=raw,snapshot=on,file=$(EFI_NAME) -vga std -serial stdio -d int,mmu -D qemu.log

run: runuefi

.PHONY: run-net
run-net: CMDLINE = init=/sh.elf net=dhcp
run-net: runuefi

.PHONY: run-desktop
run-desktop: CMDLINE = init=/desktop.elf
run-desktop: runuefi

.PHONY: run-wayland
run-wayland: CMDLINE = init=/compositor.elf
run-wayland: runuefi

# 模拟真机 UEFI 启动：q35 芯片组、关闭 i8042（无 PS/2），
# 从 xHCI 上的 USB 存储设备启动，只用 USB 键盘/鼠标输入。
# 同时关闭 64 位 PCI MMIO 窗口，避免 32 位内核访问不到 OVMF 分配的 BAR。
# 默认 4608 MiB 内存以覆盖 4 GiB 边界；可用 REAL_MEM=256 降低占用。
# 无图形环境可用 REAL_DISPLAY='-display none'（串口日志仍在终端输出）。
REAL_MEM ?= 4608
REAL_DISPLAY ?=
runreal: efi $(BUILD_DIR)/OVMF_VARS.4m.fd
	qemu-system-x86_64 -machine q35,i8042=off \
		-accel tcg \
		-global q35-pcihost.pci-hole64-size=0 \
		-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0 \
		-m $(REAL_MEM) $(QEMU_NIC) -vga std $(REAL_DISPLAY) -serial stdio \
		-drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd \
		-drive if=pflash,format=raw,snapshot=on,file=$(BUILD_DIR)/OVMF_VARS.4m.fd \
		-drive if=none,id=bootdisk,format=raw,snapshot=on,file=$(EFI_NAME) \
		-device qemu-xhci,id=xhci \
		-device usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1 \
		-device usb-kbd,bus=xhci.0,port=2 \
		-device usb-mouse,bus=xhci.0,port=3 \
		-d guest_errors -D qemu.log

runuefi64: efi64 $(BUILD_DIR)/OVMF_VARS.4m.fd
	qemu-system-x86_64 -drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd -drive if=pflash,format=raw,file=$(BUILD_DIR)/OVMF_VARS.4m.fd -drive if=ide,index=0,format=raw,file=$(EFI64_NAME) -vga std -serial stdio -d int,mmu -D qemu64.log

runbios: all
	qemu-system-i386 -hda a.img -kernel $(BUILD_DIR)/my_kernel.bin -vga std -append "init=$(init)" -serial stdio -d int,mmu -D qemu.log

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)/arch $(BUILD_DIR)/fs $(BUILD_DIR)/kernel $(BUILD_DIR)/src/kernel

# 编译参数戳子：内容不变就不更新 mtime，内容变了就让 $(OBJ) 全部重编。
FLAG_STAMP = $(BUILD_DIR)/.flags
$(FLAG_STAMP): FORCE | $(BUILD_DIR)
	@printf '%s\n' '$(CFLAGS)' > $@.tmp
	@if ! cmp -s $@.tmp $@ 2>/dev/null; then mv $@.tmp $@; else rm -f $@.tmp; fi
$(OBJ): $(FLAG_STAMP)
FORCE:

$(EFI_BUILD_DIR): | $(BUILD_DIR)
	mkdir -p $(EFI_BUILD_DIR)

# 自动推导规则：build/%.o 由 %.c 编译而来
$(BUILD_DIR)/%.o: %.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# Hotplug parses HID descriptors on a 4 KiB task stack. Keep parser scratch
# outside that stack and fail the build if its frame grows past the budget.
$(BUILD_DIR)/arch/usb_hid.o: arch/usb_hid.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -Werror=frame-larger-than=1024 -c $< -o $@

$(BUILD_DIR)/kernel.o: src/kernel/main.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/kernel/auto_user.o: src/kernel/auto_user.c
	mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

# 明确的汇编规则
$(BUILD_DIR)/%.o: %.s
	mkdir -p $(dir $@)
	$(AS) -f elf32 $< -o $@

# 链接生成内核镜像
$(BUILD_DIR)/my_kernel.bin: $(OBJ) linker.ld
	$(LD) $(LDFLAGS) -T linker.ld -o $@ $(OBJ)

# 构建用户程序
USER_CC = gcc
USER_CFLAGS = -m32 -ffreestanding -nostdlib -nostartfiles -static -Wall -Wextra -Werror=implicit-function-declaration -fno-pie -fno-pic -no-pie -fno-stack-protector -fno-asynchronous-unwind-tables -mno-sse -mno-sse2 -Iinclude -Wl,-n -Wl,--build-id=none -Wl,-Ttext=0x800000 -Wl,-z,norelro -Wl,--no-warn-rwx-segments -MMD -MP
USER_DIR = user

# 用户程序列表（user-install 和 user 目标共用，避免重复维护）
USER_PROGS = hello shell test desktop forktest fdtests hello2 sh init compositor wayland_client dmesg fstest pipetest usbinput ps uname free uptime input proctest scrolltest
USER_PROGS += wltest net
USER_ELFS = $(addprefix $(USER_DIR)/,$(addsuffix .elf,$(USER_PROGS)))
# Include prebuilt Linux i386 executables and libraries on request. Always
# rebuild the tree so removing a previous command-line list also takes effect.
LINUX_ELFS ?=
LINUX_LIBS ?=
LINUX_GLIBC ?= 0
LINUX_RUNTIME = $(if $(filter 1,$(LINUX_GLIBC)),$(foreach lib,ld-linux.so.2 libc.so.6,$(shell $(CC) -m32 -print-file-name=$(lib))))
LINUX_LIB_ARGS = $(foreach lib,$(LINUX_RUNTIME) $(LINUX_LIBS),--linux-lib $(lib))
$(EFI_ROOTFS): $(USER_ELFS) $(LINUX_ELFS) $(LINUX_LIBS) tools/mk_efi_image.py makefile FORCE | $(EFI_BUILD_DIR)
	python3 tools/mk_efi_image.py rootfs --output $@ $(LINUX_LIB_ARGS) $(USER_ELFS) $(LINUX_ELFS)

LINUX_DIR = $(BUILD_DIR)/linux32
$(LINUX_DIR)/lxhello: tools/linux_hello.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -Wall -Wextra -static -no-pie -s $< -o $@

$(LINUX_DIR)/lxpie: tools/linux_hello.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -Wall -Wextra -fPIE -static-pie -s $< -o $@

$(LINUX_DIR)/lxdyn: tools/linux_hello.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -Wall -Wextra -fPIE -pie -s $< -o $@

.PHONY: test-linux-elf linux-elf-image
LINUX_TESTS = $(addprefix $(LINUX_DIR)/,lxstart lxhello lxpie lxdyn lxmissing lxproc)
$(LINUX_DIR)/lxstart: tools/linux_start.asm
	mkdir -p $(dir $@)
	$(AS) -f elf32 $< -o $@.o
	$(LD) -m elf_i386 -nostdlib -z noexecstack $@.o -o $@

$(LINUX_DIR)/lxproc: tools/linux_process.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -Wall -Wextra -fPIE -pie -s $< -o $@

$(LINUX_DIR)/lxmissing: tools/linux_hello.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -fPIE -pie -s -Wl,--dynamic-linker=/lib/absent.so $< -o $@

linux-elf-image: LINUX_GLIBC = 1
linux-elf-image: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(USER_ELFS) $(LINUX_TESTS)
	python3 tools/mk_efi_image.py rootfs --output $(LINUX_DIR)/rootfs.img $(LINUX_LIB_ARGS) $(USER_ELFS) $(LINUX_TESTS)
	EFI_CMDLINE=init=/lxstart python3 tools/mk_efi_image.py efi --output $(LINUX_DIR)/disk.img --esp-dir $(LINUX_DIR)/esp \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(LINUX_DIR)/rootfs.img

test-linux-elf: linux-elf-image
	python3 tools/test_uefi_boot.py --linux-elf --image $(LINUX_DIR)/disk.img --memory 256 --output-dir $(LINUX_DIR)

NET_DIR = $(BUILD_DIR)/network
$(NET_DIR)/lxnet: tools/linux_net.c
	mkdir -p $(dir $@)
	$(CC) -m32 -O2 -Wall -Wextra -static -no-pie -s $< -o $@

.PHONY: test-net net-image
net-image: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(USER_ELFS) $(NET_DIR)/lxnet
	python3 tools/mk_efi_image.py rootfs --output $(NET_DIR)/rootfs.img $(USER_ELFS) $(NET_DIR)/lxnet
	EFI_CMDLINE='init=/sh.elf net=dhcp' python3 tools/mk_efi_image.py efi --output $(NET_DIR)/disk.img \
		--esp-dir $(NET_DIR)/esp --app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(NET_DIR)/rootfs.img

.PHONY: test-net-stack
test-net-stack: | $(BUILD_DIR)
	$(CC) -std=c11 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined \
		-fno-omit-frame-pointer -iquote include tools/test_net.c net/ipv4.c net/dhcp.c net/socket.c net/tcp.c \
		-o $(BUILD_DIR)/test-net-stack
	$(BUILD_DIR)/test-net-stack

test-net: net-image test-net-stack
	python3 tools/test_uefi_boot.py --network --image $(NET_DIR)/disk.img --memory 256 --output-dir $(NET_DIR)

.PHONY: test-user-shell
$(EFI_BUILD_DIR)/shell-disk.img: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(USER_ELFS) tools/sh-cases.sh tools/mk_efi_image.py makefile
	python3 tools/mk_efi_image.py rootfs --output $(EFI_BUILD_DIR)/shell-root.img $(USER_ELFS) tools/sh-cases.sh
	EFI_CMDLINE=init=/sh.elf python3 tools/mk_efi_image.py efi --output $@ --esp-dir $(EFI_BUILD_DIR)/shell-esp \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(EFI_BUILD_DIR)/shell-root.img

test-user-shell: $(EFI_BUILD_DIR)/shell-disk.img
	python3 tools/test_uefi_boot.py --user-shell --image $< --memory 256 --output-dir build/user-shell
	python3 tools/test_uefi_boot.py --user-shell --image $< --memory 256 --ps2 --output-dir build/user-shell
# user-install 里这些程序写入镜像时用的是去掉 .elf 的名字
USER_INSTALL_NAMES = $(patsubst %.elf,%,$(USER_ELFS))
DEPS = $(OBJ:.o=.d) $(USER_DIR)/lib/crt0.d $(USER_ELFS:.elf=.d)

$(USER_DIR)/lib/crt0.o: $(USER_DIR)/lib/crt0.c
	$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(USER_DIR)/hello2.elf: $(USER_DIR)/hello2.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/sh.elf: $(USER_DIR)/sh.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/desktop.elf: USER_CFLAGS += -O2
$(USER_DIR)/compositor.elf $(USER_DIR)/wayland_client.elf: USER_CFLAGS += -O2

$(USER_DIR)/%.elf: $(USER_DIR)/%.c
	$(USER_CC) $(USER_CFLAGS) -e _start -o $@ $<
	strip --strip-all $@

$(USER_DIR)/forktest.elf: $(USER_DIR)/forktest.c $(USER_DIR)/forktest_lib.h
	$(USER_CC) $(USER_CFLAGS) -e _start -o $@ $<
	strip --strip-all $@

$(USER_DIR)/fdtests.elf: $(USER_DIR)/fdtests.c $(USER_DIR)/forktest_lib.h
	$(USER_CC) $(USER_CFLAGS) -e _start -o $@ $<
	strip --strip-all $@

$(USER_DIR)/compositor.elf: $(USER_DIR)/compositor.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/wayland_client.elf: $(USER_DIR)/wayland_client.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/dmesg.elf: $(USER_DIR)/dmesg.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/uname.elf: $(USER_DIR)/uname.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/net.elf: $(USER_DIR)/net.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -O2 -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/fstest.elf: $(USER_DIR)/fstest.c $(USER_DIR)/forktest_lib.h
	$(USER_CC) $(USER_CFLAGS) -e _start -o $@ $<
	strip --strip-all $@

$(USER_DIR)/pipetest.elf: $(USER_DIR)/pipetest.c $(USER_DIR)/forktest_lib.h
	$(USER_CC) $(USER_CFLAGS) -e _start -o $@ $<
	strip --strip-all $@

user: $(USER_ELFS)

# 把用户程序写入 a.img（ext2 根文件系统）。
# init 程序在镜像里叫 `init`，其余都带 .elf 后缀。
user-install: user
	@set -e; for p in $(USER_PROGS); do \
		debugfs -w a.img -R "rm $$p.elf" >/dev/null 2>&1 || true; \
		debugfs -w a.img -R "rm $$p"     >/dev/null 2>&1 || true; \
	done
	@set -e; for p in $(USER_PROGS); do \
		if [ "$$p" = init ]; then dst=init; else dst=$$p.elf; fi; \
		echo "  INSTALL  $$dst"; \
		debugfs -w a.img -R "write $(USER_DIR)/$$p.elf $$dst"; \
	done

# 运行命令
# 默认 `make run` 走 EFI/OVMF；如需旧的 BIOS 直启，用 `make runbios init=./hello.elf`
init ?= /init
runiso: iso
	qemu-system-x86_64 -drive if=pflash,format=raw,file=ovmf/OVMF.4m.fd -cdrom antigravity.iso -hda a.img -vga std -serial stdio -d int,mmu -D qemu.log

clean:
	rm -rf $(BUILD_DIR) *.o *.bin *.d $(EFI_DIR) $(EFI_NAME) \
		$(EFI64_DIR) $(EFI64_NAME) \
		$(ISO_DIR)/boot/kernel.bin \
		$(USER_DIR)/*.elf $(USER_DIR)/*.d $(USER_DIR)/lib/*.o $(USER_DIR)/*.o

# 头文件依赖（-MMD -MP 生成）。放在最后，首次构建时这些文件还不存在。
-include $(DEPS)
