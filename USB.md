# USB 存储和输入支持

## 第四阶段的 x86-64 存储

`make runreal` 使用两块虚拟 USB 盘，分别用于 UEFI 引导和持久根目录。`make runusb` 将同样的第四阶段系统写到一块 USB 盘上，使用独立的 EFI 和 ext2 分区。**写盘会覆盖目标盘原有数据**，操作步骤见 [单 U 盘启动](UEFI.md#第四阶段单-u-盘启动)。

`root=/dev/usb0` 选择 xHCI 上符合条件的 USB 大容量存储设备。支持 BOT、LUN 0 和 512 字节逻辑扇区，暂不支持 UAS。驱动可从整盘、MBR 的 0x83 分区或 GPT 的 Linux 文件系统分区中识别卷标为 `AKAOS` 或 `ANTIGRAVITY` 的干净 ext2 根卷。后续读写限定在选中的范围内。`make test-xhci` 覆盖卷标、文件系统状态、GPT 校验和与分区边界，`make test-stage4-usb` 覆盖 QEMU 单盘重启。

## i386 输入支持

AkaOS 的 32 位内核支持 UHCI、OHCI、EHCI 和 xHCI 控制器上的 USB 键盘、相对移动鼠标及集线器。
各控制器共用 HID 解码、按键重复、锁定灯和输入队列。PS/2 输入仍可用。
内核尚无 USB 存储、UAS、音频、摄像头、网络、蓝牙及厂商专有设备的类驱动。
从 USB 启动时，UEFI 加载器将根文件系统读入 RAM，重启后写入内容会丢失。

## 主控制器和拓扑

| 控制器 | 已实现的输入路径 | 已通过的 QEMU 验证 |
|---|---|---|
| UHCI | USB 1.x 低速和全速，使用 PCI I/O 端口 | 全速键鼠直连、两层全速集线器、模拟低速键盘 |
| OHCI | USB 1.x 低速和全速，使用 MMIO 和 HCCA | 全速键鼠直连、两层全速集线器、模拟低速键盘 |
| EHCI | USB 2.0 高速，根端口低速和全速设备转交给配套控制器 | 同一控制器上的 USB 启动盘和高速键鼠、ICH9 的 EHCI 与三台 UHCI |
| xHCI | 独立的设备槽和传输环，可与旧控制器同时运行 | 直连、两层全速集线器、xHCI 鼠标和 UHCI 键盘并用 |

在 shell 运行 `input` 或 `cat /proc/input` 可查各类控制器运行数量及当前键鼠接口总数。
启动行 `Native USB keyboards at startup: N` 只记录初始枚举结果。若需确定键盘接在哪台控制器上，
可在 `dmesg.elf` 或串口日志中查看带有 `uhci`、`ohci`、`ehci`、`xhci` 前缀的 `keyboard ready` 和 `mouse ready`。

- `arch/usb.c` 先启动 xHCI，再接管 EHCI 共享端口，随后依次扫描 UHCI 和 OHCI 的所有 PCI 功能。
  直接接在 EHCI 根端口上的低速、全速设备需要可用的配套控制器。经高速集线器的分割事务已实现，尚待实机验证。
- UHCI、OHCI 和 EHCI 最多共用 8 台控制器、32 个设备地址和 16 个周期输入端点。每台控制器独占 4 个 4 KiB DMA 页。
  集线器占用设备地址和状态通知端点。已分配地址的存储等设备保留地址，避免重复复位。
  只解析首个配置和接口的默认备用设置，每个接口使用一个中断 IN 端点。配置和报告描述符各限 4096 字节。
- xHCI 另有 1 台控制器、16 个设备槽和 32 个输入端点的上限。每个设备使用独立的 EP0 控制传输环，
  各输入端点也有独立传输环和报告缓冲区。SuperSpeed 输入和 USB 3 集线器路径尚未验证。
- 两组驱动都支持多个 HID 接口、热插拔及最多五层集线器，每台外接集线器最多 15 个端口。
  拔出设备时释放已按下的键和鼠标按钮。旧控制器上的集线器若无法恢复状态通知端点，会改为每秒查询端口状态。
- 定时中断只做有界的完成处理、报告提交和按键重复。枚举、错误恢复及锁定灯同步由进程读取输入时推进。
  无进程读取输入时，已配置设备仍可产生事件，新设备枚举和移除清理须等到输入服务被调用。

内核使用低地址 DMA 内存。控制器 MMIO 必须位于 4 GiB 以下，OHCI、EHCI 还需避开低 192 MiB 的内核和用户地址区。
若固件将控制器分配到高地址，可在固件设置中关闭 Above 4G Decoding 后重试。
硬件等待使用 PIT 通道 2（I/O 端口 `0x61`、`0x42`、`0x43`），需要可用的兼容 PIT。

## HID 输入

HID 驱动解析输入报告描述符，支持报告 ID、键盘数组及位图、修饰键、
鼠标按钮、相对 X/Y 轴和滚轮；兼容的 boot-protocol 键盘、鼠标可使用 boot 报告作为回退。
键盘输入复用现有 Set-1 扫描码路径，鼠标输入复用内核鼠标事件队列。
绝对坐标触摸屏、触控板手势及厂商专有报告不在当前范围内。

Caps Lock、Num Lock、Scroll Lock 状态由内核维护，初始 Num Lock 开启。
支持 Caps Lock 与 Shift 组合、数字小键盘的数字/方向切换、小键盘 Enter 和除号。
USB 键盘的锁定灯使用 HID `SET_REPORT(Output)` 更新，支持报告 ID、LED Usage
顺序及填充位；boot protocol 使用标准一字节 LED 报告。含厂商 Data 字段的共享
Output 报告不会被发送，以免改写设备配置。灯光输出失败时停止该接口的灯光更新；
不支持锁定灯的设备仍可输入。这里的灯光指 Num/Caps/Scroll 指示灯，不包括 RGB 背光。
xHCI 的可选灯光/Idle 请求超时会先停止并恢复 EP0；只有确认控制器已归还传输环后才复用缓冲区，
若无法确认 DMA 已停止则停用控制器。主机回归覆盖 STALL、持续 NAK 超时及恢复后的输入。

解析器最多接受 256 字节的输入报告、8 个报告 ID、32 个输入字段及每字段 16 个显式 Usage。
超过限制或格式不合法的描述符会被拒绝。枚举成功并不表示设备的所有附加功能均受支持。

`struct mouse_event` 增加有符号 `wheel` 字段，使用原来的结构体填充字节；
结构体大小仍为 12 字节，已有 `dx`、`dy`、`buttons` 的偏移保持不变。
旧用户程序可继续读取原有字段，新程序可通过 `sys_mouse_read()` 读取滚轮。

## 构建与验证

```sh
make efi
make test-usb-legacy-host
make test-usb-legacy
make test-usb
make test-usb-low-speed
```

- `make test-usb-legacy-host` 用 ASan/UBSan 运行总线模型和实际 HID 解码器，检查畸形描述符、
  复合设备、boot 协议回退、LED 请求失败、周期调度、端点故障、集线器查询及拔插后的资源回收。
- `make test-usb-legacy` 包含上述主机测试和表中的旧控制器及混合拓扑测试。
  UHCI、OHCI 和 ICH9 配套控制器测试使用 SATA 启动盘，禁用 PS/2 和 xHCI，单独验证 USB 输入。
  EHCI 直连测试仅用一块 USB 启动盘，在 256 和 4608 MiB RAM 下运行。其余旧控制器测试使用 256 MiB。
- `make test-usb` 还运行 HID、键盘、PS/2 鼠标和 xHCI 主机模型，以及 xHCI 直连 256/4608 MiB、
  两层集线器 256 MiB 测试。完整键鼠测试检查锁定灯、按键重复、滚轮、320 次移动、18 轮鼠标热插拔、
  拔出设备时释放 Shift 和鼠标按键、实时接口计数、shell 执行和 RAM ext2 写入读回。
- `make test-usb-low-speed` 需要 QEMU 的 `usb-redir` 组件。测试在本地套接字模拟 1.5 Mb/s 键盘，
  在 UHCI、OHCI 和 ICH9 配套控制器上检查热插入、Num Lock 输出、输入 `echo slow` 和拔出后计数恢复。
  测试不访问物理 USB 设备。

单独复测某种控制器可在 `make efi` 后执行以下命令。可将 `companion` 换成 `uhci`、`ohci`、`ehci`、`mixed` 或 `xhci`。

```sh
python3 tools/test_uefi_boot.py --usb-controller companion --usb-input --memory 256
```

旧控制器的 Make 测试记录在 `build/usb-legacy/`，xHCI 测试及直接运行脚本的默认目录为 `build/uefi-smoke/`。
可在对应子目录查看 `command.json`、`serial.log`、`usb-topology.txt` 及截图。低速键盘插入后的拓扑见 `usb-low-speed.txt`。
本次 QEMU 两层集线器的实际速率均为 12 Mb/s。真实低速设备、EHCI 高速集线器分割事务、三至五层级联和具体真机仍待验证。

## Dell Vostro 3471 实机问题修复

针对 USB 直连键盘灯不亮、无法输入的反馈，补齐以下驱动缺口；尚需在反馈机器上复测，
不能以 QEMU 或主机 MMIO 模型的通过代替具体实机验证。

- xHCI 支持独立供电控制时，先给所有根端口上电并等待至少 20 ms，再检查连接。
  原实现只在 CCS 已置位后才上电，可能永远漏掉尚未供电的端口。
- 首次初始化及控制器复位后，均等待 CNR 清零；连接稳定至少 100 ms 后重置枚举。
- USB3 链路处于 Inactive/Compliance 时，允许 CCS 尚未置位的端口通过 warm reset 恢复。
- 修正低速/全速中断端点的轮询间隔编码，增加 PCI、MMIO、端口供电及重置状态诊断。
- 修复 PS/2 鼠标九位有符号位移、溢出及错误重同步，隔离键鼠 IRQ 数据和键盘扫描码前缀。
- HID 解析临时数据移出 4 KiB 进程内核栈，避免热插拔时越界破坏堆；32 位优化构建的
  解析函数栈占用为 320 字节，并通过编译栈帧预算检查约束后续增长。

`make test-xhci` 直接运行生产 xHCI 驱动的初始化、根端口扫描及 LED 同步代码，
由 MMIO 模型检查 CNR、端口供电、去抖和 warm reset；`make test-input` 运行生产键盘
及 PS/2 鼠标解码代码。两者和 HID 测试均启用 ASan/UBSan。
完整 QEMU 输入回归增加锁定灯 Output 控制传输、Caps/Shift、小键盘及热插拔后的灯光检查。

本次最终镜像已通过直连 256/4608 MiB 和两层 USB 2 集线器 256 MiB 的完整回归，
包括 320 份鼠标报告、18 轮热插拔、锁定灯及输入状态、shell 命令和 RAM ext2 读写。
记录位于 `build/usb-realhw-verified/`。PS/2 键盘启动与 shell 回归也已通过，
记录位于 `build/usb-realhw-final/q35-ps2-256m/`。
HID、键盘/PS/2 鼠标和 xHCI 主机测试全部通过 ASan/UBSan；xHCI 模型包含 10 个检查场景。

执行 `make efi` 会在仓库根目录生成 `akaos-efi.img`。重新写入启动 U 盘后，先检查
Num Lock 是否点亮、Caps Lock 能否切换指示灯和字母大小写，再检查鼠标移动、左右键和滚轮。
如果仍无输入，串口启动日志中的 `xhci` PCI/MMIO/根端口状态可用来区分控制器接管、
供电/连接及枚举失败；锁定灯不亮本身不足以判断 USB 是否供电。

实现依据：[Intel xHCI 规范](https://cdrdv2-public.intel.com/625472/625472_xHCI_Rev1_2b.pdf)
§4.2、§5.4.8、§6.2.3.6，以及 [USB HID 1.11](https://www.usb.org/sites/default/files/hid1_11.pdf)
的 Output 报告与 `SET_REPORT` 定义。

## Vostro 3471：shell 无输入、无命令行光标

针对系统已进入 shell、USB 键盘仍无响应的反馈，进一步修复：

- Device Context 原先仅按 64 字节对齐，2048 字节的上下文可能跨越 4 KiB 页边界，
  违反 xHCI §6 Table 6-1。上下文数组改为按页对齐，DCBAA、Input Context 和
  scratch 地址数组也保证不跨页；主机测试检查 DMA 结构的页及 64 KiB 边界。
- 控制器 HCRST 后等待 1 ms 再读取寄存器，满足 Intel 控制器的复位等待要求。
- 单个设备（包括启动 USB）的控制请求超时后，先停止并恢复其 EP0，允许移除该
  设备后继续枚举键盘。只有无法确认 DMA 已停止时才停用控制器。
- boot HID 设备的报告描述符读取超时或报告协议切换失败时，尝试显式切换到 boot
  协议并重置解析状态；正常的报告 ID 协议保持原有处理。
- 内核显式配置已启用本地 APIC 的 LINT0 ExtINT 转发及优先级，保证 PIC/PIT 能唤醒
  shell 的输入等待；支持固件遗留的 xAPIC 或 x2APIC 模式。
- GOP 文本控制台新增等待输入时显示的软件下划线光标，并修复反向滚屏。
  `make test-fbcon` 检查光标移动、删除、像素恢复和滚屏；UEFI 回归还直接检查截图。

启动进入 shell 后显示 `Native USB keyboards at startup: N`。若所有控制器均不可用则显示
`USB input controller unavailable.`。这样在无法输入 `dmesg.elf` 时仍可确认初始枚举
结果。该计数是启动时的 HID 键盘接口快照，热插拔后不会更新此行。
此修订仍需在 Vostro 3471 上重新写入镜像后复测，模拟器通过不代表实机已经恢复。

本修订验证：`make efi`、HID/键盘/PS2 鼠标/帧缓冲主机测试和 17 个 xHCI 模型场景
通过；主机测试启用 ASan/UBSan。完整 QEMU 输入回归通过直连 256/4608 MiB、
两层 USB 2 集线器 256 MiB，以及 PS/2 shell 256 MiB，均包含截图光标检查。
串口、启动/最终截图及命令记录位于 `build/vostro-input-fix/`。
上述启动回归使用 xAPIC；固件遗留 x2APIC 的处理路径已代码复查，尚无运行验证。
另通过 QEMU/GDB 执行来宾指令，将入口 LINT0 设为屏蔽状态 `0x10700`、TPR 设为
`0xf0`：跳过 APIC 接管时能显示 shell 但 USB 输入无响应；执行接管后可输入并执行
`echo irq-handoff-ok`。对照记录位于 `build/irq-handoff-skipped/` 和
`build/irq-handoff-repaired/`；这验证故障机制，不能说明实机固件一定遗留相同状态。
可用 `python3 tools/test_pic_handoff.py` 重复该对照测试（需 GDB），默认记录位于
`build/pic-handoff/`。测试使用磁盘快照，并在跳过接管和正常接管两种情况下验证输入。

## 实机提示 USB input controller unavailable

这条提示表示所有 USB 控制器都未启动成功，或在启动枚举过程中被停用。
仅凭这一行无法区分 PCI/MMIO 配置、固件交接、控制器超时和 DMA 恢复失败。
此轮反馈已确认发生在实体电脑，具体失败分支仍需用更新后的镜像复测。

控制器不可用时，shell 上方现在保留以下诊断，即使键盘无法输入也能查看：

```text
USB input controller unavailable.
Reason: <具体失败原因>
Detail: 0xXXXXXXXX PCI: 0xDDDDVVVV
MMIO: 0xHHHHHHHHLLLLLLLL
```

xHCI 的 `Detail` 是失败分支保存的寄存器状态或参数。旧控制器的 `Detail` 为原始 PCI BAR 值。`PCI` 的高 16 位为设备 ID，
低 16 位为厂商 ID；`MMIO` 保留控制器 BAR 的完整 64 位地址。
若 `MMIO` 的高 32 位非零，还会提示在固件中关闭 Above 4G Decoding，
因为当前 32 位内核无法访问 4 GiB 以上的控制器寄存器。
重新写入 `akaos-efi.img` 后，如仍出现提示，请记录这四行及电脑型号。

本次同时调整 BIOS ownership 交接兼容性及 CNR 等待顺序：先请求固件交接，
再等待控制器就绪；BIOS 在 2.5 秒内未释放时尝试强制取得 OS ownership，
若仍不能取得则停止初始化并保存原因。USBLEGCTLSTS 改为保留规定字段、
关闭 SMI 使能并只清除有效的 RW1C 状态位，避免向保留位写入错误值。
接管回退及掩码参考 [Linux xHCI 固件交接实现](https://github.com/torvalds/linux/blob/master/drivers/usb/host/pci-quirks.c)
和[寄存器定义](https://github.com/torvalds/linux/blob/master/drivers/usb/host/xhci-ext-caps.h)。

`python3 tools/test_xhci.py` 的 25 个场景已通过 ASan/UBSan，新增覆盖正常/强制/拒绝
交接、交接后才清除 CNR、SMI 掩码，以及高地址 MMIO、失联 MMIO 和命令超时诊断。
HID 主机测试及 QEMU 直连 256/4608 MiB 的完整输入回归也已通过，覆盖键盘、鼠标、
滚轮、传输环回绕、18 轮热插拔、shell 命令和 RAM ext2 读写；记录位于
`build/usb-unavailable-fix/`。
高地址 MMIO 等错误字段已由模型覆盖；附加的控制器缺失/高地址 MMIO 的 QEMU 屏幕检查
因沙箱内无法创建磁盘快照临时文件、升级重跑被中止而未完成，不计为通过。
这些修改仍需在反馈的实体电脑上验证，不能据此断言已定位或解决实机故障。

## Intel A2AF：Too many scratchpad pages，Detail 0x22

实机反馈 `PCI: 0xA2AF8086`、`MMIO: 0x00000000F7210000`，失败原因为
`too many scratchpad pages`、`Detail: 0x00000022`。这里的 `0x22` 是控制器
要求的 scratchpad 页数，即 34 页；旧驱动静态池只有 32 页，因而在控制器
接管、复位和设备枚举之前拒绝初始化。该 MMIO 地址低于 4 GiB。

scratchpad 静态池现扩充至 64 个 4 KiB 页，比原来增加 128 KiB BSS。
地址数组继续按页对齐并限制在一页内；控制器启动前清零缓冲区、填入 64 位
地址，并通过 `DCBAA[0]` 提供给控制器。仍只支持报告 4 KiB DMA 页能力的
控制器；需要超过 64 页时继续明确报错，不截断硬件要求。串口启动日志增加
`scratchpad pages`，可查看控制器要求的页数。分配和启动顺序参见
[xHCI 规范](https://cdrdv2-public.intel.com/625472/625472_xHCI_Rev1_2b.pdf)
§4.20、§5.3.4 和 §6.6。

主机模型新增 0/1/31/32/34/64 页、非零页数后重新初始化为 0 页，以及
65/1023 页拒绝场景，检查控制器启动前的地址链、页对齐、地址唯一性和清零。
相同测试在旧驱动上准确复现 34 页时的 `0x22` 错误，修复后 34 个场景全部
通过 ASan/UBSan。根目录 `akaos-efi.img` 已重新构建；实体电脑需要
重新写入此镜像后复测，当前结果只确认已消除这一容量限制。

新镜像也已通过 QEMU 直连 256/4608 MiB 完整输入回归，包括键盘、鼠标、
滚轮、传输环回绕、18 轮热插拔、shell 命令、光标和 RAM ext2 读写。
记录位于 `build/usb-scratchpad-fix/`。QEMU 控制器要求 0 个 scratchpad，
34 页初始化由上述主机模型覆盖；该结果不能代替 Intel A2AF 的实机复测。

## 可输入但启动提示键盘数量为 0

该提示过去只记录启动时的原生 xHCI HID 键盘接口数，PS/2 输入和后续成功
枚举均不会更新旧行。现在启动提示改为 `Native USB keyboards at startup: N`，
并单独显示 `PS/2: ready/unavailable`，不再直接建议可正常输入的用户更换端口。

新增 `input` 命令和 `/proc/input`，每次打开都查询当前原生 USB 数量，并列出
`PS2Initialized`、`PS2Scancodes`、`USBScancodes` 及控制器诊断。
从哪条路径实际收到扫描码可以据此确认，不把 PS/2 就绪状态伪装为物理键盘数。
文件在打开时捕获快照，分段读取不会混入另一时刻的计数字段。

QEMU 256 MiB 已验证原生 USB 数量在热插拔后 `1 → 2 → 1`，PS/2 路径下
`0 → 1 → 0`；PS/2-only 启动能正常输入且 `PS2Scancodes` 增长。
256 MiB 的两种输入路径均通过新增 `proctest` 与系统命令回归；4608 MiB 完整
USB 输入回归也通过。记录位于 `build/proc-input-fix/`。
更多系统查询命令、统计范围及测试说明见 `SYSTEM.md`。
