# Antigravity OS — Agent Notes

## What this is

A 32-bit x86 bare-metal OS kernel ("Antigravity OS") with a user-mode shell,
window manager, and limited POSIX-compatible syscall interface via `int 0x80`.

## Build

```
make all                # build kernel → build/my_kernel.bin
make user               # build all userland ELF programs in user/*.elf
make user-install       # install user ELFs onto a.img (ext2 via debugfs)
make iso                # build antigravity.iso (GRUB2 bootable)
make efi                # build self-contained GPT/FAT32 UEFI USB image
make test-uefi          # USB-only q35 boot + shell at 256/4608 MiB RAM
make test-usb-hid       # host HID parser/report tests with ASan/UBSan
make test-input         # keyboard + PS/2 mouse host regression with ASan/UBSan
make test-fbcon         # GOP text cursor/scroll pixel tests with ASan/UBSan
make test-shell-edit    # kernel shell/TTY editing and caret pixels with ASan/UBSan
make test-kernel-shell  # real EFI kernel shell editing pixels through USB and PS/2
make test-serial        # bounded UART queue/FIFO tests with ASan/UBSan
make test-scroll        # 2048-line QEMU scroll workload, pixels and input
make test-xhci          # production xHCI driver against host MMIO model
make test-procfs        # generated system files with ASan/UBSan
make test-proc          # /proc, system tools and live counts via USB and PS/2
make test-usb           # HID tests + QEMU keyboard/mouse/hotplug/hub tests
make run                # run EFI/OVMF QEMU (default)
make runreal            # simulate real hardware: q35 UEFI USB boot, USB HID only
make runusb DEVICE=...  # write antigravity-efi.img to a USB device
make runbios            # run legacy BIOS QEMU (needs GRUB in a.img)
make runiso             # boot from ISO in QEMU
make clean              # remove build/ and generated artifacts
make debug              # rebuild with -Og -DDEBUG (LOG_LEVEL=3)
```

**Toolchain:** `gcc -m32` (freestanding, no stdlib), `ld -m elf_i386 -nostdlib`,
`nasm -f elf32`. The EFI shim uses `clang -target x86_64-w64-windows-gnu` and
`lld-link` — these must be present on the host.

## Real-hardware boot

The EFI path (`make efi` → `antigravity-efi.img`) is the primary boot route.
To boot on a real machine:

1. `make efi` builds `antigravity-efi.img` with GPT, a protective MBR and
   a FAT32 ESP containing `EFI/BOOT/BOOTX64.EFI`, `boot/kernel.bin` and
   `boot/rootfs.img`. The rootfs is freshly built from the current user ELFs;
   this does not modify `a.img`.
2. Unmount all target USB partitions, then `make runusb DEVICE=/dev/sdX`.
   This overwrites the selected whole disk.
3. Target machine: enable **UEFI boot** (disable Secure Boot if the shim
   isn't signed), select the USB device in the firmware boot menu.
4. The shim loads the ext2 rootfs into low RAM as a Multiboot module before
   exiting UEFI. The kernel uses it as its boot disk, so no second disk or
   native USB/NVMe storage driver is needed to launch userland. Writes to
   this boot rootfs are lost on reboot. Default init is `/sh.elf`;
   `make efi CMDLINE='init=/desktop.elf'` selects the desktop.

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
- **USB input.** The xHCI/HID path supports multiple keyboards and relative
  mice, composite HID interfaces, report descriptors, wheel input, hotplug,
  and USB 2 hubs (two levels tested; five-level implementation limit).
  SuperSpeed/USB 3 hub paths are implemented but unvalidated. One xHCI
  controller, 16 device slots and 32 HID endpoints are supported; controller
  MMIO must fit below 4 GiB. Direct input passes QEMU at 256/4608 MiB and
  two nested USB 2 hubs at 256 MiB. PIT channel 2 is required.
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
  USB counts and the accepted PS/2/USB scancode counters.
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
- `fs/` — VFS layer, ext2 read, ELF loader, devfs, ramfs, directory ops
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
  (cd, ls, cat, echo, clear, help, exit) and `|`, `>`, `<`, `2>`, `&`.
- **System information:** `ps`, `uname [-a|-s|-r|-m]`, `free`, `uptime` and
  `input` read `/proc/{tasks,version,meminfo,uptime,input}`; `/proc/mounts`
  lists mounts. PATH lookup accepts installed `.elf` tools without the suffix.
  Memory reports cover the allocatable page pool below 128 MiB, exclude
  reserved RAM, and list the fixed kernel heap separately. Uptime uses PIT ticks.
- **`make run` defaults to EFI/OVMF.** The BIOS path (`make runbios`) requires
  `a.img` to exist and be bootable via GRUB legacy.
- **`init=` boot arg** is parsed from the Multiboot command line in
  `parse_init_cmdline()`. Example: `init=/hello.elf`. The boot rootfs module
  is preferred when present; `root=` is not currently a disk selector.
- **`idm.bak`** exists in the repo root — likely a back-up of an old IDT.
  Ignore it unless debugging interrupt vectors.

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
