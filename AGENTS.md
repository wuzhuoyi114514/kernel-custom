# AkaOS — Agent Notes

## What this is

AkaOS has an i386 kernel and a native x86-64 kernel. Native programs use
int 0x80, and Linux x86-64 binaries use SYSCALL.

Stage4 on native x86-64 is the highest development priority. Develop new
kernel, driver, login, service, network, package and desktop features on this
path first. Use stage4-image for the default build and test-stage4 for the
main system regression. Keep existing i386 targets available for compatibility
and their focused regressions.

Bare make builds stage4-image. make run boots stage4 with an NVMe persistent
root. make runreal boots stage4 with USB boot storage, USB persistent root
and USB HID on q35 with i8042 disabled. Both run targets reuse S4_ROOT and
apply the data-preserving init upgrade before QEMU starts.

## Build

```
make                    # build stage4, the primary development system
make stage4-image       # native x86-64 boot images and Linux userland seed
make stage4-usb-image   # standalone stage4 GPT image with a persistent ext2 root
make test-stage4        # primary system regression on disposable NVMe/USB roots
make test-stage4-usb    # boot and reboot a disposable copy of the standalone image
make test-stage4-gl     # verify VirGL scaling and the desktop on a DRM render node
make run-stage4         # explicit alias for the default stage4 run path
make all                # build the i386 kernel → build/my_kernel.bin
make user               # build all userland ELF programs in user/*.elf
make user-install       # install user ELFs onto a.img (ext2 via debugfs)
make iso                # build akaos.iso (GRUB2 bootable)
make efi                # build self-contained GPT/FAT32 UEFI USB image
make test-uefi          # USB-only q35 boot + shell at 256/4608 MiB RAM
make kernel64 user64    # build the native kernel and static user ELF64 programs
make efi64              # package akaos64-efi.img with the x86-64 ext2 module
make runuefi64          # native shell, SMP64=4 RAM64=512 by default
make run-persistent64   # USB boot with a separate akaos64-root.img SATA disk
make stage3-image       # native EFI and x86-64 Linux userland on a separate SATA seed
make run-stage3         # QEMU snapshots with Bash, GNU tools, Python and GCC
make test-init          # native PID 1, orphan adoption, supervision and power
make test-stage3        # glibc ABI, signals, pthreads, events, guest compilation, fsck
make test-stage2        # QEMU 1/2/4 CPUs, memory, COW, threads, USB and SATA restart
make test-stage1        # SATA reboot, ext2 check, editor, commands, config and BusyBox
make test-busybox       # pinned Linux i386 binary, downloaded on first use
make test-rootfs        # QEMU directory layout, mounts, PATH, home and nested I/O
make test-usb-hid       # host HID parser/report tests with ASan/UBSan
make test-input         # keyboard + PS/2 mouse host regression with ASan/UBSan
make test-fbcon         # GOP text cursor/scroll pixel tests with ASan/UBSan
make test-shell-edit    # kernel shell/TTY editing and caret pixels with ASan/UBSan
make test-kernel-shell  # real EFI kernel shell editing pixels through USB and PS/2
make test-serial        # bounded UART queue/FIFO tests with ASan/UBSan
make test-scroll        # 2048-line QEMU scroll workload, pixels and input
make test-xhci          # production xHCI driver against host MMIO model
make test-usb-legacy-host # USB 1.x/2.0 bus and HID model with ASan/UBSan
make test-usb-legacy    # UHCI/OHCI/EHCI, companions, mixed xHCI and hubs
make test-usb-low-speed # synthetic 1.5 Mb/s keyboard via QEMU usb-redir
make test-procfs        # generated system files with ASan/UBSan
make test-proc          # /proc, system tools and live counts via USB and PS/2
make test-usb           # HID tests + QEMU keyboard/mouse/hotplug/hub tests
make run                # stage4, NVMe persistent root, 512 MiB / 4 CPUs
make run-persistent     # USB boot, reusable akaos-root.img on virtual SATA
make runreal            # stage4, USB boot/root/HID, 4608 MiB / 4 CPUs, no PS/2
make runuefi            # i386 EFI/OVMF shell
make runusb DEVICE=...  # overwrite a whole USB disk with the standalone stage4 image
make runusb-i386 DEVICE=...  # write the legacy akaos-efi.img instead
make runbios            # direct i386 kernel boot with a local ext2 disk
make runiso             # boot from ISO in QEMU
make clean              # remove build/ and generated artifacts
make debug              # rebuild with -Og -DDEBUG (LOG_LEVEL=3)
```

**Toolchain:** `gcc -m32` (freestanding, no stdlib), `ld -m elf_i386 -nostdlib`,
`nasm -f elf32`. The EFI shim uses `clang -target x86_64-w64-windows-gnu` and
`lld-link` — these must be present on the host.

## Native x86-64 path

The native kernel lives in kernel64/ and uses linker64.ld. Its build tree is
build/x86_64/. The shim passes the SIPI page under MB flag 30. Boot firmware
allocations stay reserved. PML4 index 0 maps physical memory except for the
private 4..64 MiB ELF window in process roots. Index 1 holds high user mappings
and index 2 keeps a supervisor alias for the full physical map. Kernel entry runs with interrupts masked on
per-CPU stacks. The kernel lock serializes shared state including ext2 and
allocators. A CPU waiting for the lock must service TLB invalidations.
Linux dispatch starts in kernel64/entry.asm at linux_entry. Keep the Linux
numbers in kernel64/linux64.h separate from the native ABI. The optional
stage3-image copies host glibc binaries using tools/mk_linux64.py. Its root
is a disposable build artifact. Use include/thread64.h for the native thread API. See SYSTEM.md for limits,
commands and expected user faults in the isolation test. Keep the i386 and
x86-64 persistent root images separate. The notes below describe i386.

## Real-hardware boot

The default stage4 QEMU paths use build/stage4/nvme0n1.img or usb0.img
with a separate persistent root. For one removable disk, make stage4-usb-image
builds build/stage4/akaos-stage4-usb.img with a 64 MiB ESP and a 192 MiB
ext2 root from the clean seed. It excludes personal data from S4_ROOT.
After unmounting all partitions, `make runusb DEVICE=/dev/sdX` overwrites
the entire USB disk. The unsigned loader needs x64 UEFI with Secure Boot
off. The kernel expects xHCI BOT, LUN 0 and 512-byte sectors. Confirm
`/dev/usb0 / ext2 rw` in /proc/mounts after password setup. An unavailable
root falls back to the RAM module. Only QEMU has been verified so far.

The following instructions apply to the legacy i386 image.

1. `make efi` builds `akaos-efi.img` with GPT, a protective MBR and
   a FAT32 ESP containing `EFI/BOOT/BOOTX64.EFI`, `boot/kernel.bin` and
   `boot/rootfs.img`. The rootfs is freshly built from the current user ELFs;
   this does not modify `a.img`.
2. Unmount all target USB partitions, then `make runusb-i386 DEVICE=/dev/sdX`.
   This overwrites the selected whole disk.
3. Target machine: enable **UEFI boot** (disable Secure Boot if the shim
   isn't signed), select the USB device in the firmware boot menu.
4. The shim loads the ext2 rootfs into low RAM as a Multiboot module before
   exiting UEFI. The kernel uses it as its boot disk, so no second disk or
   native USB/NVMe storage driver is needed to launch userland. Writes to
   this boot rootfs are lost on reboot. Default init is `/sbin/init`, supervising the shell through /etc/inittab;
   `make efi CMDLINE='init=/usr/bin/desktop'` selects the desktop.

**Caveats on real hardware:**
- **EFI memory map → multiboot mmap.** The shim converts the firmware map
  to Multiboot entries and retries `ExitBootServices` using a fresh map.
  The 32-bit allocator uses RAM below its 128 MiB identity-map limit and
  reserves loader/module ranges. RAM above 4 GiB must not wrap into low RAM.
- **Frame buffer > 4 GiB.** The 32-bit kernel cannot directly address a GOP
  framebuffer above 4 GiB. A framebuffer such as `0xC0000000` is below that
  limit. Display and USB input still require validation on the target machine.
- **Low-memory handoff.** The shim, transition code, stack and boot metadata
  must stay addressable during the switch from long mode to protected mode.
  Use at least 256 MiB RAM with a contiguous low 16 MiB region for the rootfs.
- **USB input.** UHCI, OHCI, EHCI and xHCI share HID keyboard and relative
  mouse input, composite interfaces, wheel, LEDs and hotplug. Use usb_init,
  usb_tick, usb_poll and usb_input_status for all controllers. Up to eight
  legacy controllers share 32 device addresses and 16 periodic endpoints.
  One xHCI controller has another 16 slots and 32 endpoints. EHCI routes
  low/full-speed root devices to companions. Controller MMIO must fit below
  4 GiB. EHCI and xHCI USB boot pass QEMU at 256/4608 MiB. Two nested
  full-speed hubs pass on UHCI, OHCI and xHCI at 256 MiB (five-level limit).
  Real EHCI split transactions and SuperSpeed input remain unvalidated.
  PIT channel 2 is required.
  Topology work runs when an input reader calls the driver in process context.
  See `USB.md` for tests, limits and unsupported classes. PS/2 remains available.
  Root-port power precedes connection detection; CNR and debounce waits are
  bounded. USB lock LEDs use HID Output reports in process context; initial
  Num Lock is on. Dell Vostro 3471 compatibility still needs physical retesting.
- **Shell input feedback.** GOP text input shows a software underline cursor.
  The kernel shell supports Left/Right editing and Up/Down history; Backspace
  deletes the preceding character and preserves the remaining text across wraps.
  The shell labels the initial native USB count as a startup snapshot and
  reports PS/2 readiness separately. `input` or `cat /proc/input` reads live
  counts by USB controller type, aggregate HID interface counts and the
  accepted PS/2/USB scancode counters.
  xHCI DMA contexts do not cross page boundaries; EP0 timeouts isolate the
  device when DMA ownership can be recovered. An inherited enabled LAPIC is
  configured for PIC/PIT delivery before user tasks are created.
- **Text scrolling.** The console keeps characters/colors in a static RAM
  row ring and compares the final visible cells after each write; native
  framebuffer reads are avoided during text scrolling. Modes above
  4096x2048 use the direct pixel path. Graphics writers must call
  `fbcon_invalidate()` before changing framebuffer memory; text clear restores
  the shadow. COM1 is 115200 8N1 with a bounded asynchronous TX queue, drained
  opportunistically and by PIT; a full queue can drop serial bytes while
  dmesg and screen output continue.

## Architecture (how things are wired)

| Layer | Entry point | File(s) |
|---|---|---|
| Boot | `boot.s:_start` | `boot.s` |
| Kernel init | `src/kernel/main.c:kmain` | `src/kernel/main.c` |
| Syscall dispatcher | `boot.s:syscall_handler_asm` → `main.c:c_syscall_handler` | `boot.s`, `src/kernel/main.c` |
| Userland entry | `user/lib/crt0.c:_start` → `main()` | `user/lib/crt0.c` |
| EFI shim | `efi/shim.c:efi_main` → `enter_kernel_compat` | `efi/shim.c` |

- **GDT segments:** kernel code 0x08, kernel data 0x10, user code 0x1B, user data 0x23, TSS 0x28.
- **Kernel load address:** 0x00100000 (1 MiB). Stack is 16 KB at top of kernel BSS.
- **User program base:** 0x00800000, user stack top: 0x00C00000.
- **Syscall convention:** eax=number, ebx/ecx/edx/esi/edi = args 1–5. Returns in eax.
- **User-mode page directory** is created per-task; fork deep-copies the user address space.
- **`src/kernel/main.c` is ~1400 lines** and contains the syscall table,
  shell, framebuffer setup, and task management. Don't split it without
  updating the makefile OBJ list.

## Key directories

- `src/kernel/main.c` — kernel entry, syscall table, shell, most kernel logic
- `kernel/dmesg.c` — kernel ring buffer (accessible via `dmesg.elf` user program)
- `arch/` — hardware drivers (APIC, ACPI, PCI, AHCI, USB, keyboard, VGA, framebuffer, RTC, HPET)
- `fs/` — VFS layer, ext2 read/write, ELF loader, devfs, ramfs, directory ops
- `fs/procfs.c` — read-only system reports mounted at `/proc`; regular opens
  capture coherent contents shared across dup/fork and released on last close
- `user/` — userland programs and their source
- `efi/` — UEFI shim (loads kernel.bin from FAT32 ESP, converts MB2→MB1 info)
- `include/` — all kernel and userland headers
- `build/` — all `.o` and `.bin` output (gitignored)

## Important quirks

- **No C standard library.** Every program uses `-ffreestanding -nostdlib`.
  String functions, `memset`/`memcpy` are defined in the kernel (`arch/string.c`).
- **Userland uses the same freestanding headers.** `user/` programs include
  `include/syscall.h` directly — there is no libc wrapper.
- **ELF user programs are stripped** after linking (`strip --strip-all`).
- **The shell** (`user/sh.c`) is a full pipeline-capable shell with built-ins
  (cd, ls [-a -l -d], cat, echo, clear, mkdir [-p], help, exit) and `|`, `>`, `<`, `2>`, `&`.
- **System information:** `ps`, `uname [-a|-s|-r|-m]`, `free`, `uptime` and
  `input` read `/proc/{tasks,version,meminfo,uptime,input}`; `/proc/mounts`
  lists mounts. Native programs install without the `.elf` suffix in `/bin`,
  `/sbin` or `/usr/bin`. Both shells accept the old command names via PATH.
  Linux binaries go into `/usr/local/bin`. See `SYSTEM.md` and `tools/mk_efi_image.py`.
  Memory reports cover the allocatable page pool below 128 MiB, exclude
  reserved RAM, and list the fixed kernel heap separately. Uptime uses PIT ticks.
- **`make run` defaults to stage4.** Use `make runuefi` for the i386
  EFI shell. The i386 targets `make runbios`, `make runiso` and the default
  `make user-install` seed `a.img` from the i386 root if it is missing.
- **`init=` boot arg** is parsed from the Multiboot command line in
  `parse_init_cmdline()`. Example: `init=/usr/bin/hello`. The boot rootfs module
  is the default. Explicit `root=/dev/sda` or `root=/dev/sdb` selects a clean,
  labelled AKAOS ext2 disk with the bundled root as a RAM fallback.
  `make run-persistent` initializes its disk once. See `SYSTEM.md` for updates.

## Testing / debugging

- **QEMU log:** `qemu.log` is written by every run (`-D qemu.log`). Check this
  for MMU and interrupt debug dumps (`-d int,mmu`).
- **Serial output:** `serial.log` captures serial port output.
- **dmesg user program:** `dmesg.elf` reads the kernel ring buffer.
- **`debugfs`** is used to read/write the `a.img` ext2 rootfs.
  ```
  debugfs -r a.img          # read-only
  debugfs -w a.img          # read-write
  ```
- `make test-uefi` runs `tools/test_uefi_boot.py`: a single GPT USB disk,
  USB keyboard (PS/2 disabled), 256/4608 MiB RAM, and QMP shell interaction.
  It also checks RAM ext2 write/readback; `--ps2` selects PS/2 input for a
  separate regression run while retaining the same USB boot disk.
  QEMU uses `q35-pcihost.pci-hole64-size=0` plus
  `-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0` to keep PCI MMIO below
  4 GiB; the machine property alone does not disable OVMF's high aperture.
  This does not test high MMIO. Disable firmware Above 4G Decoding if the
  target offers it and the controller would otherwise be placed above 4 GiB.
  Logs and screenshots are saved under `build/uefi-smoke/`. Both ESP and
  OVMF variable storage use snapshots. No physical USB device is written.
- There is **no unit test framework**. Other verification is done by running
  QEMU and observing output or inspecting `qemu.log`.
