# 编译器和链接器设置
.DEFAULT_GOAL := stage4-image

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
S4 = $(BUILD_DIR)/stage4

# 目标文件
OBJ = $(BUILD_DIR)/boot.o $(BUILD_DIR)/kernel.o $(BUILD_DIR)/kernel/task.o $(BUILD_DIR)/kernel/fd.o $(BUILD_DIR)/kernel/pipe.o $(BUILD_DIR)/kernel/dmesg.o $(BUILD_DIR)/kernel/console.o $(BUILD_DIR)/arch/cpuid.o $(BUILD_DIR)/arch/apic.o $(BUILD_DIR)/arch/acpi.o $(BUILD_DIR)/arch/pci.o $(BUILD_DIR)/arch/ahci.o $(BUILD_DIR)/arch/rtc.o $(BUILD_DIR)/arch/hpet.o $(BUILD_DIR)/arch/usb.o $(BUILD_DIR)/arch/uhci.o $(BUILD_DIR)/arch/xhci.o $(BUILD_DIR)/arch/usb_hid.o $(BUILD_DIR)/arch/ata.o $(BUILD_DIR)/arch/debug_printf.o $(BUILD_DIR)/arch/disk.o $(BUILD_DIR)/arch/elf.o $(BUILD_DIR)/arch/fb.o $(BUILD_DIR)/arch/ext2_cat.o $(BUILD_DIR)/arch/ext2_cd.o $(BUILD_DIR)/arch/ext2_lookup.o $(BUILD_DIR)/arch/ext2_ls.o $(BUILD_DIR)/arch/gdt_flush.o $(BUILD_DIR)/arch/idt.o $(BUILD_DIR)/arch/io.o $(BUILD_DIR)/arch/keyboard.o $(BUILD_DIR)/arch/load.o $(BUILD_DIR)/arch/memory.o $(BUILD_DIR)/arch/panic.o $(BUILD_DIR)/arch/path.o $(BUILD_DIR)/arch/serial.o $(BUILD_DIR)/arch/string.o $(BUILD_DIR)/arch/vga.o $(BUILD_DIR)/fs/disk_io.o $(BUILD_DIR)/fs/inode.o $(BUILD_DIR)/fs/vfs.o $(BUILD_DIR)/fs/mount.o $(BUILD_DIR)/fs/ramfs.o $(BUILD_DIR)/fs/exec_elf.o $(BUILD_DIR)/fs/devfs.o $(BUILD_DIR)/fs/vdir.o $(BUILD_DIR)/fs/ext2_write.o $(BUILD_DIR)/fs/buffer.o $(BUILD_DIR)/arch/fbcon.o $(BUILD_DIR)/arch/tty.o $(BUILD_DIR)/arch/window.o $(BUILD_DIR)/arch/mouse.o $(BUILD_DIR)/kernel/auto_user.o

OBJ += $(BUILD_DIR)/fs/ext2_read.o $(BUILD_DIR)/fs/procfs.o $(BUILD_DIR)/arch/acpi_aml.o
OBJ += $(BUILD_DIR)/src/kernel/local_socket.o $(BUILD_DIR)/src/kernel/shared_file.o
OBJ += $(BUILD_DIR)/src/kernel/linux32.o
OBJ += $(BUILD_DIR)/arch/ohci.o $(BUILD_DIR)/arch/ehci.o
OBJ += $(BUILD_DIR)/arch/panic_screen.o
$(addprefix $(BUILD_DIR)/arch/,usb.o uhci.o ohci.o ehci.o): CFLAGS += -Werror=frame-larger-than=512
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
ISO_NAME=akaos.iso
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
		'menuentry "AkaOS" {' \
		"    multiboot2 /boot/kernel.bin init=$(init)" \
		'    boot' \
		'}' > $(ISO_DIR)/boot/grub/grub.cfg
	grub-mkrescue -o $(ISO_NAME) $(ISO_DIR)

# UEFI shim
EFI_DIR=esp
EFI_NAME=akaos-efi.img
EFI_BUILD_DIR=$(BUILD_DIR)/efi
EFI_APP=$(EFI_BUILD_DIR)/BOOTX64.EFI

EFI_CFLAGS = -target x86_64-w64-windows-gnu -ffreestanding -fno-builtin -fno-stack-protector -mno-red-zone -O2 -Wall -Wextra

# Priority: CMDLINE, explicit init= shorthand, local file, normal PID 1.
CMDLINE_FILE ?= cmdline.txt
ifeq ($(origin init),command line)
CMDLINE ?= init=$(init)
endif
CMDLINE ?= $(if $(wildcard $(CMDLINE_FILE)),$(file <$(CMDLINE_FILE)),init=/sbin/init)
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

# Legacy input and ACPI tests explicitly boot the maintenance shell.
test-uefi test-acpi test-usb test-kernel-shell test-scroll test-proc test-usb-legacy test-usb-low-speed: CMDLINE = init=/bin/sh

# USB-only boot and shell input, both below and above the 4 GiB RAM boundary.
test-uefi: efi
	python3 tools/test_uefi_boot.py

STAGE1_DIR = $(BUILD_DIR)/stage1
BUSYBOX = $(STAGE1_DIR)/busybox
BUSYBOX_SHA256 = 27e409705b29937b9a6105038d9c2e3eb8dc3e2c8d606d22872dbde7f47c000f
.PHONY: busybox busybox-image test-busybox test-stage1
# Optional, pinned Linux i386 binary. Ordinary builds stay offline.
busybox:
	@mkdir -p $(STAGE1_DIR)
	@set -e; if ! test -f $(BUSYBOX); then \
		tmp=$$(mktemp $(STAGE1_DIR)/busybox.XXXXXX); trap 'rm -f "$$tmp"' EXIT; \
		curl -fLsS --max-time 90 https://busybox.net/downloads/binaries/1.35.0-i686-linux-musl/busybox -o "$$tmp"; \
		echo "$(BUSYBOX_SHA256)  $$tmp" | sha256sum -c -; mv "$$tmp" $(BUSYBOX); \
	fi
	@echo "$(BUSYBOX_SHA256)  $(BUSYBOX)" | sha256sum -c -

busybox-image: busybox $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(USER_ELFS) $(ROOTFS_DEPS)
	python3 tools/mk_efi_image.py rootfs --output $(STAGE1_DIR)/seed.img --linux-elf $(BUSYBOX) $(USER_ELFS) $(STAGE1_SCRIPT)
	EFI_CMDLINE='init=/bin/sh $(STAGE1_ROOT)' python3 tools/mk_efi_image.py efi --output $(STAGE1_DIR)/disk.img \
		--esp-dir $(STAGE1_DIR)/esp --app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(STAGE1_DIR)/seed.img

test-busybox: busybox-image
	python3 tools/test_uefi_boot.py --busybox --image $(STAGE1_DIR)/disk.img --memory 256 --output-dir $(STAGE1_DIR)/busybox-test

test-stage1: STAGE1_ROOT = root=/dev/sda
test-stage1: STAGE1_SCRIPT = tools/stage1.sh
test-stage1: busybox-image
	python3 tools/test_uefi_boot.py --stage1 $(STAGE1_DIR)/seed.img --busybox --image $(STAGE1_DIR)/disk.img \
		--memory 256 --timeout 90 --output-dir $(STAGE1_DIR)/test

.PHONY: test-rootfs
test-rootfs: efi
	python3 tools/test_uefi_boot.py --rootfs --image $(EFI_NAME) --memory 256 --output-dir $(BUILD_DIR)/rootfs-test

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

.PHONY: test-usb-legacy-host test-usb-legacy test-usb-low-speed
test-usb-legacy-host:
	python3 tools/test_usb_legacy.py

USB_LEGACY_QEMU = python3 tools/test_uefi_boot.py --image $(EFI_NAME) --output-dir $(BUILD_DIR)/usb-legacy
USB_LEGACY_TEST = $(USB_LEGACY_QEMU) --usb-input --memory 256
test-usb-legacy: efi test-usb-legacy-host
	$(USB_LEGACY_TEST) --usb-controller uhci
	$(USB_LEGACY_TEST) --usb-controller ohci
	$(USB_LEGACY_QEMU) --usb-input --usb-controller ehci --memory 256 4608
	$(USB_LEGACY_TEST) --usb-controller companion
	$(USB_LEGACY_TEST) --usb-controller mixed
	$(USB_LEGACY_TEST) --usb-controller uhci --usb-hub --usb-hub-depth 2
	$(USB_LEGACY_TEST) --usb-controller ohci --usb-hub --usb-hub-depth 2

# Optional: some QEMU builds omit the usb-redir device.
test-usb-low-speed: efi
	$(USB_LEGACY_QEMU) --usb-low-speed --memory 256 --usb-controller uhci
	$(USB_LEGACY_QEMU) --usb-low-speed --memory 256 --usb-controller ohci
	$(USB_LEGACY_QEMU) --usb-low-speed --memory 256 --usb-controller companion

test-proc: efi
	python3 tools/test_uefi_boot.py --sysinfo --memory 256 --output-dir $(BUILD_DIR)/proc-test
	python3 tools/test_uefi_boot.py --sysinfo --ps2 --memory 256 --output-dir $(BUILD_DIR)/proc-test

test-procfs:
	python3 tools/test_procfs.py

test-usb: efi test-usb-hid test-input test-xhci test-usb-legacy
	python3 tools/test_uefi_boot.py --image $(EFI_NAME) --output-dir $(BUILD_DIR)/uefi-smoke --usb-input
	python3 tools/test_uefi_boot.py --image $(EFI_NAME) --output-dir $(BUILD_DIR)/uefi-smoke --usb-input --usb-hub --usb-hub-depth 2 --memory 256

# The native kernel and user programs live in separate build trees. No i386
# ELF files or objects enter the x86-64 module.
K64 = $(BUILD_DIR)/x86_64
K64_COMMON = -m64 -mno-red-zone -ffreestanding -fno-builtin -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -Wall -Wextra -Werror=implicit-function-declaration -Iinclude -MMD -MP
KERNEL64_CFLAGS = $(K64_COMMON) -D__KERNEL__ -DAG_NATIVE64 -mgeneral-regs-only -O2 -ffunction-sections -fdata-sections
K64_SRC = $(wildcard kernel64/*.c) arch/string.c arch/rtc.c arch/keyboard.c arch/fb.c arch/fbcon.c arch/ext2_lookup.c fs/inode.c fs/ext2_read.c fs/ext2_write.c
K64_SRC += arch/pci.c arch/usb.c arch/uhci.c arch/ohci.c arch/ehci.c arch/xhci.c arch/usb_hid.c arch/mouse.c
K64_SRC += arch/e1000.c net/ipv4.c net/socket.c net/tcp.c net/dhcp.c
K64_SRC += arch/disk.c arch/ahci.c fs/disk_io.c fs/buffer.c
K64_SRC += arch/panic.c arch/panic_screen.c
K64_OBJ = $(K64)/entry.o $(K64_SRC:%.c=$(K64)/%.o)
$(K64)/%.o: %.c makefile
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL64_CFLAGS) -c $< -o $@

$(K64)/entry.o: kernel64/entry.asm
	@mkdir -p $(dir $@)
	$(AS) -f elf64 $< -o $@

$(BUILD_DIR)/kernel64.bin: $(K64_OBJ) linker64.ld
	$(LD) -m elf_x86_64 -nostdlib --gc-sections -z max-page-size=0x1000 -T linker64.ld -o $@ $(K64_OBJ)

kernel64: $(BUILD_DIR)/kernel64.bin

U64 = $(K64)/user
U64_MAIN = init initctl sh uname cp mv rm touch grep find edit stage2 net compositor wayland_client desktop64
U64_RAW = hello ps free uptime input wltest
U64_ELFS = $(addprefix $(U64)/,$(addsuffix .elf,$(U64_MAIN) $(U64_RAW)))
$(U64)/seat_keymap.h: tools/mk_wayland_keymap.py
	python3 -B $< $@
$(U64)/desktop64.o $(U64)/compositor.o $(U64)/wltest.o: $(U64)/seat_keymap.h
$(U64)/desktop64.o $(U64)/compositor.o $(U64)/wltest.o: K64_COMMON += -I$(U64)
$(U64)/%.o: user/%.c makefile
	@mkdir -p $(dir $@)
	$(CC) $(K64_COMMON) -mcmodel=large -Os -c $< -o $@

$(addprefix $(U64)/,$(addsuffix .elf,$(U64_MAIN))): $(U64)/%.elf: $(U64)/%.o $(U64)/lib/crt0.o
$(addprefix $(U64)/,$(addsuffix .elf,$(U64_RAW))): $(U64)/%.elf: $(U64)/%.o
$(U64_ELFS):
	$(LD) -m elf_x86_64 -nostdlib -s -Ttext-segment=0x8000000000 -z max-page-size=4096 -o $@ $^

-include $(K64_OBJ:.o=.d) $(U64_ELFS:.elf=.d) $(U64)/lib/crt0.d
.PHONY: user64 test-stage2
user64: $(U64_ELFS)
$(K64)/rootfs.img: $(U64_ELFS) tools/mk_efi_image.py $(wildcard rootfs/etc/*) makefile
	python3 tools/mk_efi_image.py rootfs --output $@ $(U64_ELFS)

EFI64_NAME = akaos64-efi.img
EFI64_DIR = esp64
efi64: $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img
	python3 tools/mk_efi_image.py efi --output $(EFI64_NAME) --esp-dir $(EFI64_DIR) \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin --rootfs $(K64)/rootfs.img

PERSISTENT64_ROOT ?= $(if $(wildcard akaos64-root.img),akaos64-root.img,$(if $(wildcard antigravity64-root.img),antigravity64-root.img,akaos64-root.img))
.PHONY: persistent64-image run-persistent64
persistent64-image: $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img
	EFI_CMDLINE='$(CMDLINE) root=/dev/sda' python3 tools/mk_efi_image.py efi --output $(K64)/persistent.img \
		--esp-dir $(K64)/esp --app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin --rootfs $(K64)/rootfs.img

run-persistent64: persistent64-image
	python3 tools/mk_efi_image.py persistent --rootfs $(K64)/rootfs.img --output "$(PERSISTENT64_ROOT)"
	qemu-system-x86_64 $(QEMU64) -drive if=ide,index=0,format=raw,file="$(PERSISTENT64_ROOT)" \
		-drive if=none,id=usbboot,format=raw,snapshot=on,file=$(K64)/persistent.img \
		-device qemu-xhci,id=xhci -device usb-storage,bus=xhci.0,drive=usbboot,bootindex=1 \
		-device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0

test-stage2: efi64 persistent64-image
	python3 tools/test_stage2.py --image $(EFI64_NAME) --persistent $(K64)/persistent.img --seed $(K64)/rootfs.img

# Separate Linux x86-64 demo disk. Neither running nor testing changes the seed.
.PHONY: stage3-image run-stage3 test-stage3
$(K64)/stage3: tools/stage3.c makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -pthread -O2 -fPIE -pie $< -o $@

$(K64)/linux.img: $(K64)/stage3 $(U64_ELFS) tools/mk_linux64.py tools/mk_efi_image.py $(wildcard rootfs/etc/*) makefile
	python3 -B tools/mk_linux64.py $@ $(K64)/stage3 $(U64_ELFS)

stage3-image: $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img $(K64)/linux.img
	EFI_CMDLINE='init=/bin/sh root=/dev/sda' python3 tools/mk_efi_image.py efi --output $(K64)/linux-efi.img \
		--esp-dir $(K64)/linux-esp --app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin --rootfs $(K64)/rootfs.img

run-stage3: stage3-image
	qemu-system-x86_64 $(QEMU64) -cpu max -drive if=ide,index=0,format=raw,snapshot=on,file=$(K64)/linux.img \
		-drive if=none,id=usbboot,format=raw,snapshot=on,file=$(K64)/linux-efi.img \
		-device qemu-xhci,id=xhci -device usb-storage,bus=xhci.0,drive=usbboot,bootindex=1 \
		-device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0

test-stage3: stage3-image
	python3 -B tools/test_stage3.py --image $(K64)/linux-efi.img --seed $(K64)/linux.img

# runusb writes a fresh stage4 system, never the QEMU user's persistent disk.
.PHONY: runusb-i386
runusb: stage4-usb-image
runusb: USB_IMAGE = $(S4_USB_IMAGE)
runusb-i386: efi
runusb-i386: USB_IMAGE = $(EFI_NAME)
runusb runusb-i386:
	@test -n "$(DEVICE)" && test -b "$(DEVICE)" || \
		{ echo '用法：make $@ DEVICE=/dev/sdX（必须指定整块 USB 磁盘）'; exit 1; }
	@test "$$(lsblk -dnro TYPE "$(DEVICE)")" = disk || \
		{ echo 'DEVICE 必须是整块磁盘，不能是分区。'; exit 1; }
	@test "$$(lsblk -dnro TRAN "$(DEVICE)")" = usb || \
		{ echo '目标设备不是 USB 磁盘。'; exit 1; }
	@test "$$(lsblk -dnro LOG-SEC "$(DEVICE)")" = 512 || \
		{ echo '启动镜像需要 512 字节逻辑扇区。'; exit 1; }
	@test "$$(lsblk -bdnro SIZE "$(DEVICE)")" -ge "$$(stat -c %s "$(USB_IMAGE)")" || \
		{ echo 'USB 磁盘容量不足。'; exit 1; }
	@mounts=$$(lsblk -nro MOUNTPOINTS "$(DEVICE)") || exit 1; \
		test -z "$$(printf '%s' "$$mounts" | tr -d '[:space:]')" || \
		{ echo '目标磁盘或其分区仍在使用；请先卸载，再重试。'; exit 1; }
	@echo "  写入 $(USB_IMAGE) 到 $(DEVICE)（覆盖目标盘）"
	sudo dd if="$(USB_IMAGE)" of="$(DEVICE)" bs=1M conv=fsync status=progress
	sudo sgdisk --move-second-header "$(DEVICE)"
	@echo "  完成。在目标机的固件启动菜单中选择该 USB 的 UEFI 启动项。"

# The image contains its own rootfs; no second disk is needed.
$(BUILD_DIR)/OVMF_VARS.4m.fd: ovmf/OVMF_VARS.4m.fd | $(BUILD_DIR)
	cp $< $@

E1000_NIC = -nic user,model=e1000,ipv6=off
QEMU_NIC ?= $(if $(filter net=dhcp,$(CMDLINE)),$(E1000_NIC))
runuefi: efi $(BUILD_DIR)/OVMF_VARS.4m.fd
	qemu-system-x86_64 -m 256 $(QEMU_NIC) -drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd -drive if=pflash,format=raw,file=$(BUILD_DIR)/OVMF_VARS.4m.fd -drive if=ide,index=0,format=raw,snapshot=on,file=$(EFI_NAME) -vga std -serial stdio -d int,mmu -D qemu.log

# The fourth-stage native x86-64 system is the default development target.
# Use runuefi explicitly for the older i386 shell path.
run: run-stage4

.PHONY: run-net
run-net: CMDLINE = init=/bin/sh net=dhcp
run-net: runuefi

.PHONY: run-desktop
run-desktop: CMDLINE = init=/usr/bin/desktop
run-desktop: runuefi

.PHONY: run-wayland
run-wayland: CMDLINE = init=/usr/bin/compositor
run-wayland: runuefi

# 模拟真机 UEFI 启动：第四阶段使用 q35 芯片组、关闭 i8042（无 PS/2），
# 从 xHCI 上的 USB 存储设备启动，只用 USB 键盘/鼠标输入。
# 保留低地址 PCI MMIO 配置，与现有 USB 和固件回归保持一致。
# 默认 4608 MiB 内存以覆盖 4 GiB 边界；可用 REAL_MEM=256 降低占用。
# 无图形环境可用 REAL_DISPLAY='-display none'（串口日志仍在终端输出）。
REAL_MEM ?= 4608
REAL_DISPLAY ?=
# Keep the writable root outside build/ so make clean leaves it intact.
PERSISTENT_ROOT ?= $(if $(wildcard akaos-root.img),akaos-root.img,$(if $(wildcard antigravity-root.img),antigravity-root.img,akaos-root.img))
PERSISTENT_DIR = $(BUILD_DIR)/persistent
.PHONY: persistent run-persistent
persistent: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(EFI_ROOTFS)
	python3 tools/mk_efi_image.py persistent --rootfs $(EFI_ROOTFS) --output "$(PERSISTENT_ROOT)"
	EFI_CMDLINE='$(CMDLINE) root=/dev/sda' python3 tools/mk_efi_image.py efi --output $(PERSISTENT_DIR)/disk.img \
		--esp-dir $(PERSISTENT_DIR)/esp --app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(EFI_ROOTFS)

REAL_BOOT_IMAGE = $(EFI_NAME)
runreal: run-stage4-real
run-persistent: persistent
run-persistent: REAL_BOOT_IMAGE = $(PERSISTENT_DIR)/disk.img
run-persistent: REAL_DISK = -drive if=ide,index=0,format=raw,file="$(PERSISTENT_ROOT)"
run-persistent: $(BUILD_DIR)/OVMF_VARS.4m.fd
	qemu-system-x86_64 -machine q35,i8042=off \
		-accel tcg \
		-global q35-pcihost.pci-hole64-size=0 \
		-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0 \
		-m $(REAL_MEM) $(QEMU_NIC) -vga std $(REAL_DISPLAY) -serial stdio \
		-drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd \
		-drive if=pflash,format=raw,snapshot=on,file=$(BUILD_DIR)/OVMF_VARS.4m.fd \
		-drive if=none,id=bootdisk,format=raw,snapshot=on,file=$(REAL_BOOT_IMAGE) $(REAL_DISK) \
		-device qemu-xhci,id=xhci \
		-device usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1 \
		-device usb-kbd,bus=xhci.0,port=2 \
		-device usb-mouse,bus=xhci.0,port=3 \
		-d guest_errors -D qemu.log

# Stage-four real-hardware simulation. The boot ESP and persistent root both
# travel over xHCI, matching a machine with USB-only storage and HID input.
.PHONY: run-stage4-real
run-stage4-real: $(S4)/usb0.img $(S4)/seed.img $(BUILD_DIR)/OVMF_VARS.4m.fd
	python3 tools/mk_efi_image.py persistent --upgrade-init --rootfs $(S4)/seed.img --output "$(S4_ROOT)"
	qemu-system-x86_64 -machine q35,i8042=off -cpu max -smp $(SMP64) \
		-accel tcg -global q35-pcihost.pci-hole64-size=0 \
		-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0 -m $(REAL_MEM) \
		-nic user,model=rtl8139 -device AC97 $(S4_GRAPHICS) $(REAL_DISPLAY) -serial stdio \
		-drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd \
		-drive if=pflash,format=raw,snapshot=on,file=$(BUILD_DIR)/OVMF_VARS.4m.fd \
		-drive if=none,id=bootdisk,format=raw,snapshot=on,file=$(S4)/usb0.img \
		-drive if=none,id=rootdisk,format=raw,file="$(S4_ROOT)" \
		-device qemu-xhci,id=xhci \
		-device usb-storage,bus=xhci.0,port=1,drive=bootdisk,bootindex=1 \
		-device usb-storage,bus=xhci.0,port=4,drive=rootdisk \
		-device usb-kbd,bus=xhci.0,port=2 -device usb-mouse,bus=xhci.0,port=3 \
		-d guest_errors -D qemu.log

SMP64 ?= 4
RAM64 ?= 512
QEMU64 = -machine q35 -m $(RAM64) -smp $(SMP64) -vga std -serial stdio \
	-global q35-pcihost.pci-hole64-size=0 -fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0 \
	-drive if=pflash,format=raw,readonly=on,file=ovmf/OVMF_CODE.4m.fd \
	-drive if=pflash,format=raw,snapshot=on,file=ovmf/OVMF_VARS.4m.fd
runuefi64: efi64
	qemu-system-x86_64 $(QEMU64) -drive if=ide,index=0,format=raw,snapshot=on,file=$(EFI64_NAME)

runbios: all | a.img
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
FILE_TOOLS = cp mv rm touch grep find edit
USER_PROGS += initctl wltest net $(FILE_TOOLS)
USER_ELFS = $(addprefix $(USER_DIR)/,$(addsuffix .elf,$(USER_PROGS)))
# Include prebuilt Linux i386 executables and libraries on request. Always
# rebuild the tree so removing a previous command-line list also takes effect.
LINUX_ELFS ?=
LINUX_LIBS ?=
LINUX_GLIBC ?= 0
LINUX_RUNTIME = $(if $(filter 1,$(LINUX_GLIBC)),$(foreach lib,ld-linux.so.2 libc.so.6,$(shell $(CC) -m32 -print-file-name=$(lib))))
LINUX_LIB_ARGS = $(foreach lib,$(LINUX_RUNTIME) $(LINUX_LIBS),--linux-lib $(lib))
ROOTFS_DEPS = tools/mk_efi_image.py $(wildcard rootfs/etc/*) makefile
$(EFI_ROOTFS): $(USER_ELFS) $(LINUX_ELFS) $(LINUX_LIBS) $(ROOTFS_DEPS) FORCE | $(EFI_BUILD_DIR)
	python3 tools/mk_efi_image.py rootfs --output $@ $(LINUX_LIB_ARGS) $(foreach elf,$(LINUX_ELFS),--linux-elf $(elf)) $(USER_ELFS)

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
	EFI_CMDLINE=init=/usr/local/bin/lxstart python3 tools/mk_efi_image.py efi --output $(LINUX_DIR)/disk.img --esp-dir $(LINUX_DIR)/esp \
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
	EFI_CMDLINE='init=/bin/sh net=dhcp' python3 tools/mk_efi_image.py efi --output $(NET_DIR)/disk.img \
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
$(EFI_BUILD_DIR)/shell-disk.img: $(BUILD_DIR)/my_kernel.bin $(EFI_APP) $(USER_ELFS) tools/sh-cases.sh $(ROOTFS_DEPS)
	python3 tools/mk_efi_image.py rootfs --output $(EFI_BUILD_DIR)/shell-root.img $(USER_ELFS) tools/sh-cases.sh
	EFI_CMDLINE=init=/bin/sh python3 tools/mk_efi_image.py efi --output $@ --esp-dir $(EFI_BUILD_DIR)/shell-esp \
		--app $(EFI_APP) --kernel $(BUILD_DIR)/my_kernel.bin --rootfs $(EFI_BUILD_DIR)/shell-root.img

test-user-shell: $(EFI_BUILD_DIR)/shell-disk.img
	python3 tools/test_uefi_boot.py --user-shell --image $< --memory 256 --output-dir build/user-shell
	python3 tools/test_uefi_boot.py --user-shell --image $< --memory 256 --ps2 --output-dir build/user-shell
DEPS = $(OBJ:.o=.d) $(USER_DIR)/lib/crt0.d $(USER_ELFS:.elf=.d)

$(USER_DIR)/lib/crt0.o: $(USER_DIR)/lib/crt0.c
	$(USER_CC) $(USER_CFLAGS) -c $< -o $@

$(USER_DIR)/hello2.elf: $(USER_DIR)/hello2.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -nostartfiles -o $@ $(USER_DIR)/lib/crt0.o $<
	strip --strip-all $@

$(USER_DIR)/init.elf $(USER_DIR)/initctl.elf: $(USER_DIR)/%.elf: $(USER_DIR)/%.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -Os -o $@ $(USER_DIR)/lib/crt0.o $<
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

$(addprefix $(USER_DIR)/,$(addsuffix .elf,$(FILE_TOOLS))): $(USER_DIR)/%.elf: $(USER_DIR)/%.c $(USER_DIR)/lib/crt0.o
	$(USER_CC) $(USER_CFLAGS) -Os -o $@ $(USER_DIR)/lib/crt0.o $<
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

# The legacy i386 disk is local. Seed it once, even after a fresh clone.
a.img: | $(EFI_ROOTFS)
	python3 tools/mk_efi_image.py persistent --rootfs $(EFI_ROOTFS) --output "$@"

# 旧式 BIOS 磁盘沿用相同的目录布局，保留用户文件和已有配置。
USER_IMAGE ?= a.img
ifeq ($(USER_IMAGE),a.img)
user-install: | a.img
endif
user-install: user
	python3 tools/mk_efi_image.py install --image "$(USER_IMAGE)" $(USER_ELFS)

# 运行命令
# 默认运行第四阶段；旧的 BIOS 直启使用 make runbios init=./hello.elf。
init ?= /init
runiso: iso | a.img
	qemu-system-x86_64 -drive if=pflash,format=raw,snapshot=on,file=ovmf/OVMF.4m.fd -cdrom akaos.iso -hda a.img -vga std -serial stdio -d int,mmu -D qemu.log

clean:
	rm -rf $(BUILD_DIR) *.o *.bin *.d $(EFI_DIR) $(EFI_NAME) \
		$(EFI64_DIR) $(EFI64_NAME) \
		$(ISO_DIR)/boot/kernel.bin \
		$(USER_DIR)/*.elf $(USER_DIR)/*.d $(USER_DIR)/lib/*.o $(USER_DIR)/*.o

# 头文件依赖（-MMD -MP 生成）。放在最后，首次构建时这些文件还不存在。
-include $(DEPS)

# Fourth-stage native x86-64 system. Only the run target creates a persistent copy.
S4_USB_IMAGE = $(S4)/akaos-stage4-usb.img
S4_ROOT ?= $(if $(wildcard akaos-stage4-root.img),akaos-stage4-root.img,$(if $(wildcard antigravity-stage4-root.img),antigravity-stage4-root.img,akaos-stage4-root.img))
S4_PROGRAMS = $(S4)/login $(S4)/pkg $(S4)/tone $(S4)/wifi $(S4)/wlan \
	$(S4)/useradd $(S4)/userdel $(S4)/passwd $(S4)/su $(S4)/sudo $(S4)/groups $(S4)/wayland-demo \
	$(S4)/drm-run $(S4)/drm-demo
S4_DRM_FLAGS = -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $$(pkg-config --cflags libdrm)
$(S4)/drm-run: stage4/drm/runtime.c stage4/drm/bochs.c stage4/drm/linux.c stage4/drm/protocol.c stage4/drm/linux.h stage4/drm/protocol.h include/aka_pci.h stage4/userdb.h makefile
$(S4)/drm-demo: stage4/drm/demo.c stage4/drm/protocol.c stage4/drm/protocol.h makefile
$(S4)/drm-abi: tools/drm_abi.c stage4/drm/linux.c stage4/drm/protocol.c stage4/drm/protocol.h stage4/drm/linux.h include/aka_pci.h stage4/userdb.h makefile
$(S4)/drm-run $(S4)/drm-demo $(S4)/drm-abi:
	@mkdir -p $(dir $@)
	$(CC) $(S4_DRM_FLAGS) $(filter %.c,$^) -o $@
$(S4)/xdg-shell-client.h: /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
	@mkdir -p $(dir $@)
	wayland-scanner client-header $< $@
$(S4)/xdg-shell-protocol.c: /usr/share/wayland-protocols/stable/xdg-shell/xdg-shell.xml
	@mkdir -p $(dir $@)
	wayland-scanner private-code $< $@
$(S4)/wayland-demo: stage4/wayland-demo.c $(S4)/xdg-shell-client.h $(S4)/xdg-shell-protocol.c makefile
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie -I$(S4) $< $(S4)/xdg-shell-protocol.c -o $@ $$(pkg-config --cflags --libs wayland-client xkbcommon)
$(S4)/login $(S4)/passwd $(S4)/su $(S4)/sudo: LDLIBS += -lcrypt
$(S4)/wlan: stage4/wifi.c makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@ $(LDLIBS)
$(S4)/%: stage4/%.c stage4/userdb.h makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@ $(LDLIBS)

$(S4)/seed.img: $(S4_PROGRAMS) stage4/pkg.py $(K64)/stage3 $(U64_ELFS) tools/mk_linux64.py tools/mk_efi_image.py $(wildcard rootfs/etc/*) makefile
	python3 -B tools/mk_linux64.py --stage4 $(S4) $@ $(K64)/stage3 $(U64_ELFS)

# Keep the larger graphics runtime separate from the persistent and USB roots.
.PHONY: stage4-hyprland-image stage4-hyprland-shm-image run-stage4-hyprland run-stage4-hyprland-shm test-stage4-hyprland test-stage4-aquamarine
.PHONY: test-stage4-hyprland-shm test-stage4-hyprland-direct test-stage4-kitty
S4_HYPRLAND_BUILD ?= $(BUILD_DIR)/hypr-src/hyprland-build/Hyprland
S4_AQUAMARINE_LIB ?= $(BUILD_DIR)/hypr-aquamarine/prefix/lib/libaquamarine.so.15
S4_HYPRLAND_INPUTS := $(S4_PROGRAMS) stage4/pkg.py $(K64)/stage3 $(U64_ELFS) tools/mk_linux64.py tools/mk_efi_image.py tools/hyprland_runtime.py $(wildcard rootfs/etc/*) makefile
$(S4)/hyprland.img: $(S4_HYPRLAND_INPUTS)
	python3 -B tools/mk_linux64.py --stage4 $(S4) --hyprland $@ $(K64)/stage3 $(U64_ELFS)
stage4-hyprland-image: $(S4)/nvme0n1.img $(S4)/hyprland.img
$(S4)/hyprland-shm.img: $(S4_HYPRLAND_INPUTS) $(S4_HYPRLAND_BUILD) $(S4_AQUAMARINE_LIB) $(S4)/hyprland-stage4
	python3 -B tools/mk_linux64.py --stage4 $(S4) --hyprland \
		--hyprland-build "$(S4_HYPRLAND_BUILD)" --aquamarine-lib "$(S4_AQUAMARINE_LIB)" $@ $(K64)/stage3 $(U64_ELFS)
stage4-hyprland-shm-image: $(S4)/nvme0n1.img $(S4)/hyprland-shm.img
run-stage4-hyprland run-stage4-hyprland-shm: RAM64 = 1536
run-stage4-hyprland: stage4-hyprland-image
run-stage4-hyprland-shm: stage4-hyprland-shm-image
run-stage4-hyprland: S4_HYPRLAND_ROOT = $(S4)/hyprland.img
run-stage4-hyprland-shm: S4_HYPRLAND_ROOT = $(S4)/hyprland-shm.img
run-stage4-hyprland run-stage4-hyprland-shm:
	qemu-system-x86_64 $(QEMU64) -cpu max -nic none -drive if=none,id=root,format=raw,snapshot=on,file=$(S4_HYPRLAND_ROOT) \
		-device nvme,drive=root,serial=akaos -drive if=none,id=esp,format=raw,snapshot=on,file=$(S4)/nvme0n1.img \
		-device qemu-xhci,id=xhci -device usb-storage,bus=xhci.0,drive=esp,bootindex=1 \
		-device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0
test-stage4-hyprland: override CMDLINE = init=/sbin/init
$(S4)/wayland-event-abi: tools/wayland_event_abi.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@
$(S4)/egl-abi: tools/egl_abi.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@ -lEGL -lGLESv2
$(S4)/pty-abi: tools/pty_abi.c
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@ -lutil
test-stage4-hyprland: stage4-hyprland-image $(S4)/wayland-event-abi $(S4)/egl-abi
	python3 -B tools/test_stage4.py $(S4) --hyprland-only
$(S4)/aquamarine-shm: tools/aquamarine_shm.cpp $(S4_AQUAMARINE_LIB)
	@mkdir -p $(dir $@)
	$(CXX) -std=c++26 -O2 -Wall -Wextra -Werror -Wno-missing-field-initializers \
		-isystem "$(dir $(S4_AQUAMARINE_LIB))../include" $$(pkg-config --cflags pixman-1 libdrm) \
		$< "$(S4_AQUAMARINE_LIB)" $$(pkg-config --libs hyprutils) -o $@
test-stage4-aquamarine: override CMDLINE = init=/sbin/init
test-stage4-aquamarine: stage4-hyprland-image $(S4)/aquamarine-shm
	python3 -B tools/test_stage4.py $(S4) --hyprland-only --aquamarine-lib "$(S4_AQUAMARINE_LIB)"
test-stage4-hyprland-shm test-stage4-hyprland-direct test-stage4-kitty: override CMDLINE = init=/sbin/init
test-stage4-hyprland-shm test-stage4-hyprland-direct test-stage4-kitty: stage4-hyprland-shm-image $(S4)/wayland-abi
test-stage4-kitty: $(S4)/pty-abi
	python3 -B tools/test_stage4.py $(S4) --hyprland-only --hyprland-graphics kitty
test-stage4-hyprland-shm:
	python3 -B tools/test_stage4.py $(S4) --hyprland-only --hyprland-graphics
test-stage4-hyprland-direct:
	python3 -B tools/test_stage4.py $(S4) --hyprland-only --hyprland-graphics direct

# Track the effective command line even when only a make variable changed.
# Both USB layouts use the same options. Keep user input out of shell syntax.
$(S4)/nvme0n1.cmdline $(S4)/usb0.cmdline: $(S4)/%.cmdline: FORCE
	@mkdir -p $(S4)
	@printf '%s%s\n' "$$EFI_CMDLINE" '$(if $(filter root=%,$(EFI_CMDLINE)),, root=/dev/$*)' > $@.tmp
	@if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv $@.tmp $@; fi

$(S4)/nvme0n1.img $(S4)/usb0.img: $(S4)/%.img: $(S4)/%.cmdline $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img makefile
	EFI_CMDLINE="$$(cat $<)" python3 tools/mk_efi_image.py efi --output $@ \
		--esp-dir $(S4)/esp-$* --app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin --rootfs $(K64)/rootfs.img

# A single removable disk has its own stage4 root alongside the EFI partition.
$(S4_USB_IMAGE): $(S4)/usb0.cmdline $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img $(S4)/seed.img tools/mk_efi_image.py makefile
	EFI_CMDLINE="$$(cat $<)" python3 tools/mk_efi_image.py efi --output $@ \
		--esp-dir $(S4)/esp-usb --app $(EFI_APP) --kernel $(BUILD_DIR)/kernel64.bin \
		--rootfs $(K64)/rootfs.img --root-partition $(S4)/seed.img

.PHONY: stage4-image stage4-usb-image run-stage4 test-stage4 test-stage4-usb
$(S4)/credentials: tools/credentials.c makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@
stage4-usb-image: $(S4_USB_IMAGE)
stage4-image: $(S4)/nvme0n1.img $(S4)/usb0.img $(S4)/seed.img stage4-usb-image
S4_GRAPHICS ?= -vga std
run-stage4: $(S4)/nvme0n1.img $(S4)/seed.img
	python3 tools/mk_efi_image.py persistent --upgrade-init --rootfs $(S4)/seed.img --output "$(S4_ROOT)"
	qemu-system-x86_64 $(subst -vga std,$(S4_GRAPHICS),$(QEMU64)) -cpu max -nic user,model=rtl8139 -device AC97 -drive if=none,id=root,format=raw,file="$(S4_ROOT)" \
		-device nvme,drive=root,serial=akaos -drive if=none,id=esp,format=raw,snapshot=on,file=$(S4)/nvme0n1.img \
		-device qemu-xhci,id=xhci -device usb-storage,bus=xhci.0,drive=esp,bootindex=1 \
		-device usb-kbd,bus=xhci.0 -device usb-mouse,bus=xhci.0

# These regressions require the normal PID 1 and the root for each device.
test-stage4 test-stage4-usb test-stage4-gl test-stage4-drm test-panic: override CMDLINE = init=/sbin/init
$(S4)/wayland-abi: tools/wayland_abi.c include/aka_wm.h include/mouse.h makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@
$(S4)/apps-abi: tools/apps_abi.c makefile
	@mkdir -p $(dir $@)
	$(CC) -std=gnu11 -Wall -Wextra -Werror -O2 -fPIE -pie $< -o $@
test-stage4: stage4-image $(S4)/credentials $(S4)/wayland-abi $(S4)/apps-abi
	python3 -B tools/test_stage4.py $(S4)

.PHONY: test-stage4-drm
test-stage4-drm: stage4-image $(S4)/drm-abi
	python3 -B tools/test_stage4.py $(S4) --drm-only

.PHONY: test-stage4-cmdline
test-stage4-cmdline: $(BUILD_DIR)/kernel64.bin $(EFI_APP) $(K64)/rootfs.img $(S4)/seed.img
	python3 -B tools/test_stage4_cmdline.py $(S4)

.PHONY: test-panic
test-panic: $(S4)/nvme0n1.img $(S4)/seed.img
	python3 -B tools/test_panic.py

test-stage4-usb: stage4-usb-image
	python3 -B tools/test_stage4.py $(S4) --usb-image-only

# Optional host-backed virtio-gpu path. Plain test-stage4 also runs without EGL.
S4_RENDER ?= /dev/dri/renderD128
.PHONY: test-stage4-gl run-stage4-gl
test-stage4-gl: stage4-image $(S4)/credentials $(S4)/wayland-abi $(S4)/apps-abi
	python3 -B tools/test_stage4.py $(S4) --gpu $(S4_RENDER)
run-stage4-gl: S4_GRAPHICS = -vga none -device virtio-vga-gl -display gtk,gl=on
run-stage4-gl: run-stage4

# PID 1 regression images include a small native orphan-adoption helper.
INIT_TEST = $(BUILD_DIR)/init-test
$(INIT_TEST)/initprobe32.elf: tools/init_probe.c $(USER_DIR)/lib/crt0.o
	mkdir -p $(dir $@)
	$(USER_CC) $(USER_CFLAGS) -Os -o $@ $(USER_DIR)/lib/crt0.o $<
$(INIT_TEST)/initprobe64.o: tools/init_probe.c
	mkdir -p $(dir $@)
	$(CC) $(K64_COMMON) -mcmodel=large -Os -c $< -o $@
$(INIT_TEST)/initprobe64.elf: $(INIT_TEST)/initprobe64.o $(U64)/lib/crt0.o
	$(LD) -m elf_x86_64 -nostdlib -s -Ttext-segment=0x8000000000 -z max-page-size=4096 -o $@ $^
.PHONY: test-init
test-init: efi efi64 $(INIT_TEST)/initprobe32.elf $(INIT_TEST)/initprobe64.elf
	python3 -B tools/test_init.py
