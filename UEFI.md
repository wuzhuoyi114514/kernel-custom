# UEFI 实机启动

`make efi` 生成可写入 USB 的 `antigravity-efi.img`。镜像使用 GPT 分区表、
保护 MBR 和 64 MiB FAT32 EFI 系统分区，包含：

- `EFI/BOOT/BOOTX64.EFI`：x64 UEFI 加载器。
- `boot/kernel.bin`：完整的 32 位内核。
- `boot/rootfs.img`：16 MiB ext2 根文件系统，包含当前构建的用户程序。
- `cmdline.txt`：默认 `init=/sh.elf`，启动支持管道和重定向的用户态 shell。

固件先把内核和根文件系统载入内存，再退出 UEFI 并进入 32 位内核。
因此启动用户态不需要第二块磁盘，也不依赖内核的 USB 存储或 NVMe 驱动。
根文件系统的写入只保留在内存中，重启后恢复镜像中的内容。
构建会新建 `build/efi/rootfs.img`，不会改写已有的 `a.img`。

## 构建与验证

除了内核工具链，还需要 `python3`、`sgdisk`、`mkfs.vfat`、`mtools`
（`mcopy`、`mmd`）和 `mkfs.ext2`。构建不需要 root 或挂载镜像。

```sh
make efi
make runuefi
make test-uefi
```

`make run` 同样运行 UEFI/OVMF，默认只连接这一个启动镜像。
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
make efi CMDLINE='init=/desktop.elf'
```

命令行显式指定的 `CMDLINE` 优先；否则读取项目根目录的 `cmdline.txt`
（若存在），再使用默认值。每次构建均重新生成镜像中的命令行，避免沿用旧参数。

要把 Linux i386 程序加入根文件系统，见 [Linux ELF 的打包和验证方法](SYSTEM.md#运行-linux-i386-elf)。
默认构建只安装原生程序。

需要启用有线网络时，使用 `make efi CMDLINE='init=/sh.elf net=dhcp'`。
当前驱动仅支持一块 PCI 82540EM，已在 QEMU 的 E1000 上验证，实体网卡尚未验证。
默认配置保留本机回环。启动和排查方法见 [网络设计](NETWORK.md)。

## 写入 USB 并启动

1. 用 `lsblk -o NAME,SIZE,MODEL,MOUNTPOINTS` 找到目标 USB 整盘设备，
   例如 `/dev/sdX`。卸载其所有已挂载分区。
2. 执行 `make runusb DEVICE=/dev/sdX`。**该命令会覆盖选定磁盘上的内容**；
   不要传入系统盘或分区设备（如 `/dev/sdX1`）。
3. 在目标机固件中关闭 Secure Boot（加载器未签名），启用 x64 UEFI 启动。
   在启动菜单选择 USB 的 UEFI 启动项。
4. 看到 `$ ` 提示符后，可运行 `ls`、`hello.elf`、`dmesg.elf`。

shell 等待输入时应显示下划线光标。提示符上方会保留
`USB keyboards detected: N`（启动时检测到的键盘接口数）。若 Vostro 3471
仍无法输入，请记录此行；`0` 表示初始枚举未找到键盘，
`USB input controller unavailable.` 表示控制器初始化或运行失败。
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

xHCI/HID 输入路径支持多个键盘、相对移动鼠标、复合 HID 接口、报告描述符、
滚轮和热插拔，以及 USB 2 集线器；两层拓扑已验证，实现的级联深度上限为五层。
SuperSpeed 和 USB 3 集线器处理路径已实现，但尚未完成运行时验证。
实现管理一台 xHCI 控制器，最多 16 个设备 slot 和 32 个 HID 输入端点；
控制器 MMIO 仍须在 4 GiB 以下。可用 PS/2 键鼠作为其他输入路径。
`make test-usb` 覆盖 HID 主机测试以及 QEMU 键鼠、滚轮、传输环回绕和热插拔测试。
直连输入已在 256 MiB / 4608 MiB RAM 下通过，两层 USB 2 集线器已在 256 MiB 下通过；
当前 QEMU 输入设备不提供 SuperSpeed 版本，SuperSpeed / USB 3 集线器路径仍未验证。
驱动等待需要可用的 PIT 通道 2；
拓扑扫描和枚举由进程读取输入时推进。实际硬件还需在目标机器上验证。
详细测试结果、支持范围和资源限制见 [USB.md](USB.md)。
USB 存储、音频及网络等内核类驱动不在该输入路径范围内。
可用 COM1 串口查看加载器和内核启动日志。

`make efi64` / `make runuefi64` 使用相同 GPT 镜像布局，但启动的是实验性
原生 64 位内核，目前只向 COM1 输出信息并等待，不包含完整用户态。
