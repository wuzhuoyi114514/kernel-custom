# USB 输入支持

Antigravity OS 的现代 USB 输入路径使用 xHCI 主控制器和 HID 类驱动。
本次实现面向键盘、相对移动鼠标和 USB 集线器；它不是通用的 USB 设备驱动集合。
USB 存储、UAS、音频、摄像头、网络、蓝牙及厂商专有设备尚无内核类驱动。
UEFI 从 USB 启动时，仍由固件将根文件系统加载到 RAM，内核不通过 USB 存储访问启动盘。

## 主控制器和拓扑

- 管理一台 PCI xHCI 控制器，最多 16 个设备 slot、32 个 HID 输入端点。
- 每个设备使用独立的 EP0 控制传输环，各输入端点也有独立传输环和报告缓冲区。
- 同时枚举同一设备中的多个 HID 接口，允许复合键鼠和多个输入设备并存。
- 支持根端口及 USB 2 集线器下的设备，已验证两层集线器拓扑；实现将级联深度限制为 5 层。
- 已实现 SuperSpeed 端口和 USB 3 集线器处理路径，尚未完成运行时验证。
- 维护端口连接状态，处理设备连接、移除与重新枚举；移除时释放已按下的键和鼠标按钮。
- 定时中断执行有界的事件处理、报告提交和按键重复；按键重复依赖经过的时间，不依赖设备重复发送报告。
- 拓扑扫描、枚举及错误恢复在读取键盘或鼠标的进程上下文中执行，不在定时中断内阻塞。
  没有进程读取输入时，已配置设备仍可产生输入事件，但新设备枚举及移除清理须等待输入服务被调用。

内核仍是 32 位；xHCI 控制器 MMIO 必须位于 4 GiB 以下，DMA 缓冲区使用低地址内存。
若固件将控制器分配到高地址，可在固件设置中关闭 Above 4G Decoding 后重试。
枚举和控制传输的等待当前使用 PIT 通道 2（I/O 端口 `0x61`、`0x42`、`0x43`），
因此目标机器需要可用的兼容 PIT；只有 HPET 或其他计时器而无可用 PIT 的平台尚未覆盖。
当前实现有明确资源上限，不保证支持所有控制器、所有 USB 拓扑或所有 HID 描述符。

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
可选的灯光/Idle 请求超时会先停止并恢复 EP0；只有确认控制器已归还传输环后才复用缓冲区，
若无法确认 DMA 已停止则停用控制器。主机回归覆盖 STALL、持续 NAK 超时及恢复后的输入。

解析器最多接受 256 字节的输入报告、8 个报告 ID、32 个输入字段及每字段 16 个显式 Usage。
超过限制或格式不合法的描述符会被拒绝。枚举成功并不表示设备的所有附加功能均受支持。

`struct mouse_event` 增加有符号 `wheel` 字段，使用原来的结构体填充字节；
结构体大小仍为 12 字节，已有 `dx`、`dy`、`buttons` 的偏移保持不变。
旧用户程序可继续读取原有字段，新程序可通过 `sys_mouse_read()` 读取滚轮。

## 构建与验证

```sh
make all
make efi
make test-uefi
make test-usb-hid
make test-input
make test-xhci
make test-usb
```

`make test-uefi` 是现有 UEFI 启动及 shell 输入回归：使用 USB 启动盘、
关闭 PS/2 的 USB 键盘，在 256 MiB 和 4608 MiB RAM 下检查启动、命令输入和内存 ext2 读写。
该测试本身不覆盖所有新增 USB 功能。`make test-usb` 另外运行 HID 主机测试和
QEMU 键鼠输入测试；`make test-usb-hid` 单独运行 HID 主机测试。

本次已通过的验证：

- `make efi` 成功构建完整镜像。
- `python3 tools/test_usb_hid.py` 通过 HID 描述符和报告测试，包括复合设备的 4 个报告 ID、
  NKRO 位图、boot 回退，以及未知或截断报告不改变已保存输入状态；另外通过 100,000 组随机输入。
  使用 AddressSanitizer 和 UndefinedBehaviorSanitizer 检查内存访问及未定义行为。
- `tools/test_uefi_boot.py --usb-input` 在 256 MiB 和 4608 MiB RAM 下通过完整 guest 测试，
  覆盖键鼠并用、鼠标按钮、滚轮、320 份鼠标报告的传输环回绕、18 轮鼠标热插拔
  （超过 16 个 slot 上限）、按住鼠标按钮和 Shift 后拔出设备的状态释放。
  测试还执行 shell 命令并验证 RAM 根文件系统写入与读回。
- 相同 guest 测试通过 `--usb-hub --memory 256` 验证了一层 USB 2 集线器路径；
  最新镜像通过 `--usb-hub --usb-hub-depth 2 --memory 256` 验证了两层 USB 2 集线器路径。
- 最新镜像的 4608 MiB 直连完整回归通过，记录位于
  `build/usb-input-final/q35-usb-4608m/`；两层集线器回归记录位于
  `build/usb-hub-final/q35-usb-hub2-256m/`，其中 `usb-topology.txt` 保存实际 QEMU 拓扑。
- 未认领设备（例如启动用 USB 存储）不会重复重置；此修订后的完整两层集线器
  回归记录位于 `build/usb-final/q35-usb-hub2-256m/`。
- 按住键后即使端点不再发送新报告，主机仍能生成重复输入；松开后重复停止。
  此断言和完整两层集线器回归通过，记录位于 `build/usb-repeat-final/q35-usb-hub2-256m/`。
- PS/2 输入回归在 256 MiB RAM 下通过，记录位于 `build/usb-ps2-final/`。

早期直连测试记录位于 `build/usb-input-smoke-18/`，单层集线器记录位于
`build/usb-hub-smoke/`。测试环境的 QEMU 11.1.3 `usb-kbd` / `usb-mouse` 设备仅接受
USB 1 / USB 2 版本，无法提供 SuperSpeed 输入测试设备；因此 SuperSpeed 输入和 USB 3
集线器处理路径仍未验证，不记为通过。三至五层集线器及具体真机兼容性也尚未验证。
串口日志中的 `xhci`、`usb` 信息可用于确认控制器初始化和设备枚举状态。

EHCI/UHCI 旧路径仍保留，尚未达到与本 xHCI 输入路径相同的功能范围。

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

最新可启动镜像是仓库根目录 `antigravity-efi.img`。重新写入启动 U 盘后，先检查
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

启动进入 shell 后保留 `USB keyboards detected: N`；若控制器不可用则显示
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

这条提示表示 xHCI 控制器未启动成功，或在启动时枚举设备的过程中被停用；
仅凭这一行无法区分 PCI/MMIO 配置、固件交接、控制器超时和 DMA 恢复失败。
此轮反馈已确认发生在实体电脑，具体失败分支仍需用更新后的镜像复测。

控制器不可用时，shell 上方现在保留以下诊断，即使键盘无法输入也能查看：

```text
USB input controller unavailable.
Reason: <具体失败原因>
Detail: 0xXXXXXXXX PCI: 0xDDDDVVVV
MMIO: 0xHHHHHHHHLLLLLLLL
```

`Detail` 是失败分支保存的寄存器状态或参数；`PCI` 的高 16 位为设备 ID，
低 16 位为厂商 ID；`MMIO` 保留控制器 BAR 的完整 64 位地址。
若 `MMIO` 的高 32 位非零，还会提示在固件中关闭 Above 4G Decoding，
因为当前 32 位内核无法访问 4 GiB 以上的控制器寄存器。
重新写入 `antigravity-efi.img` 后，如仍出现提示，请记录这四行及电脑型号。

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
通过 ASan/UBSan。根目录 `antigravity-efi.img` 已重新构建；实体电脑需要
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
