# UEFI 实机启动

当前默认开发路径为第四阶段原生 x86-64 系统。`make run` 从 USB 启动并挂载 NVMe 持久根盘，`make runreal` 在关闭 PS/2 的 q35 模拟中使用 USB 启动盘、USB 持久根盘和 USB 键鼠。两者默认使用 `/sbin/init` 和多用户登录，共用 `S4_ROOT`。可用 `CMDLINE` 或项目根目录的 `cmdline.txt` 设置[内核启动参数](SYSTEM.md#内核启动参数)。

## 第四阶段单 U 盘启动

`make stage4-usb-image` 生成 `build/stage4/akaos-stage4-usb.img`。这个 258 MiB 的 GPT 镜像包含 64 MiB FAT32 EFI 系统分区和 192 MiB 可写 ext2 根分区。根分区来自干净的 `seed.img`，不会复制 QEMU 持久盘 `S4_ROOT` 上的账号设置、密码和个人文件。

写盘时请在 `make runusb` 中传入所需参数，例如 `CMDLINE='quiet'`。每次调用都会重新检查当前参数。要修改已写入的启动盘，可以直接编辑 EFI 分区根目录的 `cmdline.txt`，保留 `root=/dev/usb0`，无需重写整盘。固件提供的非空 UEFI 启动选项优先于盘上的文件。

1. 用 `lsblk -o NAME,TRAN,SIZE,MODEL,LOG-SEC,MOUNTPOINTS` 找到目标 USB 整盘，备份数据并卸载所有分区。当前内核要求 xHCI、USB 大容量存储 BOT 协议、LUN 0 和 512 字节逻辑扇区。
2. 将下面的 `/dev/sdX` 换成目标整盘设备。**写入会覆盖整盘分区表和原数据，重新写入也会清除旧的 AkaOS 账号及文件。**

   ```sh
   make runusb DEVICE=/dev/sdX
   ```

3. 在目标机启用 x64 UEFI，关闭 Secure Boot 以运行未签名的加载器，从固件启动菜单选择 U 盘。
4. 首次启动为 root 和 user 分别设密。登录后用 `cat /proc/mounts` 确认有 `/dev/usb0 / ext2 rw`。如果启动日志显示 `ext2 root module`，内核已回退到 EFI 分区随附的 16 MiB 内存根，此时文件无法跨重启保留。使用持久根时，以 root 执行 `poweroff`，关机后再拔盘。

写盘命令将备份 GPT 移到设备末端，根分区仍为 192 MiB。`make test-stage4-usb` 使用 `sfdisk` 和 `sgdisk` 检查临时镜像，在 QEMU 中用同一块 USB 盘启动两次，检查 USB 输入、账号和文件持久化、根分区外数据及 ext2 一致性。实体 USB 启动尚待验证。

## i386 兼容镜像

以下章节描述 i386 镜像。其虚拟机入口为 `make runuefi`。

`make efi` 生成可写入 USB 的 `akaos-efi.img`。镜像使用 GPT 分区表、
保护 MBR 和 64 MiB FAT32 EFI 系统分区，包含：

- `EFI/BOOT/BOOTX64.EFI`：x64 UEFI 加载器。
- `boot/kernel.bin`：完整的 32 位内核。
- `boot/rootfs.img`：16 MiB ext2 根文件系统，包含当前构建的用户程序。
- `cmdline.txt` 默认使用 `init=/sbin/init`，由 PID 1 按 `/etc/inittab` 启动用户态 Shell。

固件先把内核和根文件系统载入内存，再退出 UEFI 并进入 32 位内核。
因此启动用户态不需要第二块磁盘，也不依赖内核的 USB 存储或 NVMe 驱动。
默认根文件系统的写入只保留在内存中，重启后恢复镜像中的内容。
构建会新建 `build/efi/rootfs.img`，不会改写已有的 `a.img`。

## 虚拟 SATA 根盘

`make run-persistent` 从 `build/persistent/disk.img` 模拟 USB 启动，使用独立的
`akaos-root.img` 保存文件。`make persistent` 只准备这两个镜像。
启动参数 `root=/dev/sda` 或 `root=/dev/sdb` 显式选择第一或第二个受支持的 AHCI/ATA 磁盘。
内核接受原始 ext2 和 MBR 中的第一个 0x83 分区。要求卷标为 `AKAOS`、文件系统状态干净、
块大小 1 KiB、inode 大小 128 字节，组描述符表能装入一块。找不到合适的根盘时，
屏幕会显示警告，并使用随 EFI 加载的内存根。可通过 `cat /proc/mounts` 检查当前来源。

`make runuefi` 和单独的 i386 启动 U 盘使用内存根。i386 持久化路径在 QEMU q35
的虚拟 SATA 盘上验证，尚未在实体磁盘上测试，也没有增加原生 USB 存储或 NVMe 驱动。
镜像更新和数据保留方式见 [持久化根文件系统](SYSTEM.md#持久化根文件系统)。

## 构建与验证

除了内核工具链，还需要 `python3`、`sgdisk`、`mkfs.vfat`、`mtools`
（`mcopy`、`mmd`）以及 e2fsprogs 的 `mkfs.ext2` 和 `debugfs`。构建不需要 root 或挂载镜像。
根目录布局和程序路径见 [根文件系统](SYSTEM.md#根文件系统)。

```sh
make efi
make runuefi
make test-uefi
make test-rootfs
```

`make runuefi` 运行 i386 UEFI/OVMF，默认只连接这一个启动镜像。
`make test-uefi` 使用 q35、xHCI USB 启动盘和 USB 键盘，分别验证 256 MiB
及 4608 MiB RAM：从内存根文件系统进入 shell，通过 QMP 输入命令并检查
`echo boot-ok`、`hello.elf` 的输出及任务退出，并通过重定向和 `cat` 验证
内存 ext2 根文件系统的写入和读回（`hello.elf > /tmp/boot-test` 后读回
`Hello, World!`），拒绝出现页错误或内核异常。
测试关闭 PS/2 控制器，磁盘和 OVMF 变量均使用快照；串口日志、QEMU 日志和
屏幕截图保留在 `build/uefi-smoke/`，不需要连接 `a.img`。
QEMU 显式设置 `q35-pcihost.pci-hole64-size=0`，并通过
`-fw_cfg name=opt/ovmf/X-PciMmio64Mb,string=0` 关闭 OVMF 的 64 位 PCI MMIO
窗口，让 xHCI 的 MMIO 保持在 32 位内核可访问的低地址范围；仅设置 QEMU
窗口大小不足以阻止 OVMF 分配高地址。这不验证 4 GiB 以上的设备 MMIO。
若只验证引导，可在构建后运行
`python3 tools/test_uefi_boot.py --boot-only --memory 256`。
PS/2 键盘回归检查可运行
`python3 tools/test_uefi_boot.py --ps2 --memory 256`；启动盘仍使用 USB。
可通过启动参数选择其他程序，例如：

```sh
make efi CMDLINE='init=/usr/bin/desktop'
```

命令行显式指定的 `CMDLINE` 优先；否则读取项目根目录的 `cmdline.txt`
（若存在），再使用默认值。每次构建均重新生成镜像中的命令行，避免沿用旧参数。

要把 Linux i386 程序加入根文件系统，见 [Linux ELF 的打包和验证方法](SYSTEM.md#运行-linux-i386-elf)。
默认构建只安装原生程序。

需要启用有线网络时，使用 `make efi CMDLINE='init=/bin/sh net=dhcp'`。
当前驱动仅支持一块 PCI 82540EM，已在 QEMU 的 E1000 上验证，实体网卡尚未验证。
默认配置保留本机回环。启动和排查方法见 [网络设计](NETWORK.md)。

## 写入 i386 镜像并启动

1. 用 `lsblk -o NAME,SIZE,MODEL,MOUNTPOINTS` 找到目标 USB 整盘设备，
   例如 `/dev/sdX`。卸载其所有已挂载分区。
2. 执行 `make runusb-i386 DEVICE=/dev/sdX`。**该命令会覆盖选定磁盘上的内容**，
   不要传入系统盘或分区设备（如 `/dev/sdX1`）。
3. 在目标机固件中关闭 Secure Boot（加载器未签名），启用 x64 UEFI 启动。
   在启动菜单选择 USB 的 UEFI 启动项。
4. 看到 `$ ` 提示符后，可运行 `ls`、`hello.elf`、`dmesg.elf`。

shell 等待输入时应显示下划线光标。提示符上方的
`Native USB keyboards at startup: N` 是所有原生 USB 控制器初始枚举到的键盘接口总数。
`0` 表示当时尚未发现 USB 键盘，PS/2 就绪状态单独显示。热插拔后运行 `input`
或 `cat /proc/input` 查看各类控制器和键鼠的当前数量。
若出现 `USB input controller unavailable.`，说明没有正在运行的 USB 控制器，
请记录屏幕上的 Reason、Detail、PCI 和 MMIO 信息。
修订后的镜像需要重新写入启动 U 盘才会生效。

也可把 `esp/` 中的上述文件复制到已有的 FAT32 EFI 系统分区，保持路径不变。
本镜像使用 UEFI 启动，不需要启用 Legacy/CSM。

## Dell Vostro 3471 设置

开机出现 Dell 标志时按 F2 进入 BIOS，确认以下设置：

- `Boot Sequence → Boot List Options` 选择 UEFI。
- `System Configuration → USB Configuration` 中启用
  `Enable USB Boot Support`、`Enable Front USB Ports` 和 `Enable Rear USB Ports`。
- `Secure Boot → Secure Boot Enable` 关闭，以运行当前未签名加载器。

保存后重启，按 F12 打开一次性启动菜单，选择 USB 的 UEFI 启动项。
以上菜单依据 [Dell Vostro 3471 官方手册](https://dl.dell.com/topicspdf/vostro-3471-desktop_owners-manual2_en-us.pdf)；
USB 选项也见 [Dell System Configuration 页面](https://www.dell.com/support/manuals/en-us/vostro-3471-desktop/vostro3471_sff_setupspecs/system-configuration-screen-options?guid=guid-2a298925-aeae-49a3-9062-f35d0532ec34&lang=en-us)。

建议先将键盘直接插到后置 USB 2.0 端口，并直接连接启动 USB，暂时移除
USB 集线器、扩展坞及其他 USB 设备。这是为简化设备拓扑作出的排查建议，
不保证该端口由特定控制器管理。看到 GOP 日志只说明固件图形初始化已执行；
仍需继续确认内核、根文件系统和键盘初始化日志。

## 兼容范围

建议目标机器至少提供 256 MiB RAM，并在低地址有可分配的连续 16 MiB
区域供加载器放置根文件系统。完整内核仍是 32 位，GOP 显存和控制器 MMIO
必须位于 4 GiB 以下；显示兼容性仍取决于具体设备。
若固件提供 Above 4G Decoding 选项，可关闭该选项，让 PCI 控制器的 MMIO
放在低地址。若设备仍被分配到 4 GiB 以上，当前内核不能使用该控制器。

UHCI、OHCI、EHCI 和 xHCI 共用 HID 键鼠输入，支持复合接口、按键重复、
锁定灯、滚轮、热插拔及集线器。直接接在 EHCI 根端口的低速和全速设备需交给配套控制器。
PS/2 输入仍可用。驱动等待需要可用的 PIT 通道 2，拓扑扫描和枚举由进程读取输入时推进。

`make test-usb` 覆盖主机模型和 QEMU 键鼠回归。EHCI 和 xHCI 均已在 256 和 4608 MiB RAM
下验证同一控制器上的 USB 启动盘、键盘和鼠标。UHCI、OHCI 和 ICH9 配套控制器测试用 SATA 启动盘。
`make test-usb-low-speed` 单独验证 1.5 Mb/s 模拟键盘。两层全速集线器已在 256 MiB 下通过。
真实低速设备、EHCI 高速集线器分割事务、SuperSpeed 输入和 USB 3 集线器仍待验证。
详细测试结果、支持范围和资源限制见 [USB.md](USB.md)。
USB 存储、音频及网络等内核类驱动不在该输入路径范围内。
可用 COM1 串口查看加载器和内核启动日志。

## 原生 x86_64 启动

使用 `make efi64` 构建 `akaos64-efi.img`，或用 `make runuefi64 RAM64=4608 SMP64=4` 进入原生 64 位用户态 Shell。`make run-persistent64` 使用独立 SATA 根盘。构建、测试和功能边界见 [SYSTEM.md](SYSTEM.md#第二阶段的原生-x86_64-系统)。

64 位路径在 UEFI 长模式下接管四级页表。EFI 保留高地址内存描述符，在 1 MiB 以下申请一页用于启动其他 CPU。若没有可用的低地址页或 MADT，内核仅使用启动核。需要 NX、xAPIC 和 PIT 通道 2。当前未支持五级分页固件和 x2APIC 模式。USB 控制器的 BAR 仍须位于 4 GiB 以下。验证范围为 QEMU 与 OVMF，尚未在物理机器上验证多核启动。

使用 `make run-stage3` 在 QEMU 中从独立的 EFI 镜像引导，挂载包含 Linux x86_64 程序的 SATA 根盘快照。退出后修改丢弃。详见 [第三阶段的 Linux 兼容层](SYSTEM.md#第三阶段的-linux-x86_64-兼容层)。
