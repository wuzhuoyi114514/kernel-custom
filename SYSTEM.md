# 用户 Shell 与系统查询

默认启动的 `/sh.elf` 支持交互输入、`sh -c '命令'`、`sh 文件 参数...` 和从标准输入读取脚本。
用 `help` 查看内建命令。方向键浏览历史和移动光标，Tab 补全命令或路径，
Ctrl+A/E 跳到行首或行尾，Ctrl+U 清空当前行，空行按 Ctrl+D 退出。
Ctrl+C 可取消当前输入、中断前台 Shell 循环和等待终端输入的 `cat` 或 `read`。

```sh
describe() { printf 'item=%s\n' "$1"; }
for item in 'two words' hello; do describe "$item"; done > /tmp/items
while read -r line; do echo "$line"; done < /tmp/items
case "$(uname -m)" in i386) echo x86 ;; *) echo other ;; esac
(cd /tmp && cat items | cat)
```

最后一条命令只改变子 Shell 的工作目录。管道的各级支持简单命令和函数。
使用 `export` 传递环境变量，`set --` 和 `shift` 管理位置参数。脚本支持
`if`、`case`、`for`、`while`、`until`、`break`、`continue` 和 `return`。
`{ ...; }` 在当前 Shell 中执行，`(...)` 隔离变量和目录变化。用 `&` 启动后台管道，
`jobs` 查看状态，`wait "$!"` 等待最近的后台任务。重定向按书写顺序生效。

每行最多 1023 字节，跨行命令缓冲区 8192 字节，历史保留 16 行。每条命令最多有
64 个参数（含命令名），管道最多 15 级，实际可用进程槽由系统中其他任务决定。
通配符限于路径的最后一段。暂不支持复合语句直接接管道、here-document、
`trap`、终端进程组、`fg`/`bg`、Bash 数组和函数局部变量。

`make test-user-shell` 在独立镜像中用 USB 和 PS/2 键盘启动 QEMU，执行
`tools/sh-cases.sh` 并和宿主 `/bin/sh` 的输出逐字比较。日志位于 `build/user-shell/`。

## 运行 Linux i386 ELF

用户 shell 和 `init=` 都可以启动 Linux i386 小端 ELF32。可以直接运行使用
`int 0x80` 的程序、静态可执行文件和能自行重定位的静态 PIE。动态链接的
程序还需要把对应的 32 位解释器和共享库放进根文件系统。

宿主机有 GCC 的 32 位 glibc 开发文件和静态库时，可用仓库示例生成镜像。

```sh
make efi LINUX_ELFS='build/linux32/lxhello build/linux32/lxpie build/linux32/lxdyn' LINUX_GLIBC=1
```

上面的三个目标分别用 `gcc -m32 -static -no-pie`、`gcc -m32 -static-pie` 和
`gcc -m32 -fPIE -pie` 编译 `tools/linux_hello.c`。启动镜像后在用户 shell 运行
`lxhello check`、`lxpie check` 或 `lxdyn check`，成功时显示
`Linux libc OK check Antigravity OS 0.1 i386`。

使用自己的程序时，把路径按空格分隔传给 `LINUX_ELFS`，镜像中保留文件名，
放在根目录。用 `make run` 或 `make runreal` 时也要带上这些选项，因为它们会重新构建镜像。
静态程序可以省略 `LINUX_GLIBC=1`。该开关通过 `gcc -m32` 查找
`ld-linux.so.2` 和 `libc.so.6`。其他库可用 `LINUX_LIBS` 指定，文件名应与依赖名一致。
构建脚本在 `/lib`、`/lib32`、`/usr/lib32` 及 i386 多架构目录安装硬链接。
镜像的 ext2 总容量为 16 MiB。动态解释器必须能通过 `PT_INTERP` 中的绝对路径找到。

原生 ELF 沿用 8 至 9 MiB 的代码区。Linux 主程序和堆使用
`0x08000000` 至 `0x0A000000` 之间的地址，固定地址程序通常从 `0x08048000` 开始，
PIE 的加载偏移为 `0x08000000`。私有映射区有 28 MiB，栈有 256 KiB。
参数和环境变量各最多 64 个，每个字符串含结尾零字节最多 8192 字节。

兼容层实现了常用的文件与目录操作、重定向、管道、`fork/execve/waitpid`、
`brk`、私有 `mmap/mmap2`、`mprotect`、`munmap`、单线程 TLS 和单调时钟。
Linux i386 程序可以通过独立系统调用或旧式 `socketcall` 使用 IPv4 TCP、UDP 和 ICMP 回显。
尚不支持 ELF64、多线程、完整的信号处理和共享文件映射。
未实现的系统调用返回 `ENOSYS`。当前页表只区分可写和只读，无法禁止执行，
不支持 `PROT_NONE`。缺少 RDRAND 时 `AT_RANDOM` 使用较弱的计时值，
不能依赖它提供密码学随机性。请只运行可信程序。

`make test-linux-elf` 用独立的 `build/linux32/disk.img` 做 QEMU 回归，
以无 libc 的 Linux 程序作为 PID 1，再执行原生 shell。测试覆盖三种 glibc 构建、
非法镜像和缺失解释器、跨页参数、文件和内存操作、父子进程隔离、异常退出及原生程序。
测试中两个子进程会分别触发 `SIGSEGV` 和 `SIGILL`，父进程检查终止原因后继续运行。

## IPv4 网络

在宿主运行 `make run-net`，进入用户 shell 后用 `net` 查看 DHCP 配置，
用 `net ping 10.0.2.2` 检查虚拟网关。默认启动只启用本机回环，
可以用 `net ping 127.0.0.1` 自测。DNS、HTTP 和套接字用法见 [网络设计](NETWORK.md)。

## Wayland 图形演示

在用户 Shell 输入 `compositor` 启动两个客户端。按 Tab 切换焦点，用方向键
移动窗口，也可以用鼠标左键拖动标题栏。按 Q 退出并返回 Shell。
在宿主机运行 `make run-wayland` 可以直接启动演示，此时退出会进入内核 Shell。
协议范围、共享内存接口和测试方法见 [WAYLAND.md](WAYLAND.md)。

## 系统查询与输入诊断

本轮在现有进程、文件描述符和 VFS 之上补充 Linux 风格的系统查询功能。
重新构建并启动 `antigravity-efi.img` 后，可在 shell 直接运行：

```text
input
ps
uname -a
free
uptime
ls /proc
cat /proc/mounts
```

shell 支持省略已安装程序的 `.elf` 后缀。以上命令也可使用原文件名，
如 `input.elf` 和 `ps.elf`。外部命令可以使用现有的管道和重定向：

```text
ps > /tmp/processes
cat /tmp/processes
```

## “能输入，但键盘数量是 0”

旧提示是启动时原生 xHCI HID 键盘接口的单次快照，不包含 PS/2 路径，
也不会随着后续枚举或热插拔更新。新启动提示明确区分：

```text
Native USB keyboards at startup: 0
PS/2: ready. Live status: cat /proc/input
```

运行 `input` 或 `cat /proc/input` 会重新取得当前状态：

| 字段 | 含义 |
|---|---|
| USBController | 原生 xHCI 控制器是否运行 |
| USBKeyboards / USBMice | 当前已启用的原生 HID 键盘/鼠标接口数量 |
| PS2Initialized | i8042 键盘路径初始化是否成功 |
| PS2Scancodes | 从 IRQ1 实际接受的扫描码字节数 |
| USBScancodes | USB 驱动注入键盘解码器的扫描码字节数 |
| USBError / USBDetail | 可用时列出控制器失败原因与详情 |
| USBPCI / USBMMIO | 控制器 PCI 标识与完整 MMIO 地址 |

输入命令后，`PS2Scancodes` 非零说明系统确实从 PS/2 路径收到了输入；
该路径也可能由固件提供兼容输入。初始化成功本身不能证明物理键盘数量。
两个扫描码计数都是启动以来的累计字节数，包括前缀和松键，且不是按键次数。
USB 接口计数也不等同于物理设备数。每次重新打开文件都会刷新结果。

## 查询范围

`/proc` 提供 `version`、`uptime`、`meminfo`、`mounts`、`tasks`、`input` 和 `net`。
这些文件只读；普通文件描述符在打开时保存内容，分段读取和 seek 使用同一份
快照。dup/fork 共享文件偏移，最后一个引用关闭时释放快照。

`ps` 列出 PID、父 PID、状态和程序名。程序名在执行 ELF 时设置，fork 时继承。
`uname` 支持 `-s`、`-r`、`-m`、`-a` 及其组合。共享 C 启动代码现从加载器的
原始栈读取 argc、argv、envp，使这些命令参数可正常传入。

`free` 和 `/proc/meminfo` 统计当前分配器管理的低地址页面池，排除保留区域，
上限仍为 128 MiB；这不是机器安装的全部 RAM。固定内核堆单独列出。
`uptime` 来自 PIT 中断累计时间，精度为 10 ms。

这些系统工具使用 Antigravity 原生系统调用 ABI。Linux 程序也可通过兼容层读取 `/proc`。

## 验证

- `make test-input`：生产键盘/PS/2 鼠标路径，ASan/UBSan。
- `make test-procfs`：生产 procfs 的分段读取、边界、快照与分配失败，ASan/UBSan。
- `make test-proc`：USB 与 PS/2 启动，运行 `proctest`、系统查询命令和热插拔计数检查。

本轮 QEMU 验证记录位于 `build/proc-input-fix/`：256 MiB USB 与 PS/2 的系统查询
回归通过；4608 MiB 的完整 USB 输入回归通过，包含鼠标、滚轮、传输环回绕、
热插拔、shell 光标和 RAM ext2 读写。实体电脑的实际输入路径仍需用新镜像确认。

## 滚屏性能

文字控制台用普通内存保存字符、前景色和背景色，滚屏时轮换行；一次写入中的
多次换行只刷新最终可见且变化的字符，不再每行读回整幅显存。字形、清屏和
像素回退路径使用 32 位像素访问，并保留 RGB/BGR 顺序、行间距与屏幕边缘。
文字状态支持至 512 列、256 行（4096×2048 像素）；更大模式保留像素滚屏。
两份字符网格和行状态约增加 513 KiB 静态内核内存，不占固定内核堆。

桌面、`/dev/fb` 和直接 framebuffer 映射在绘图前放弃文字缓存；下次文字清屏
重新建立缓存。新图形写入路径也必须遵守 `fbcon_invalidate()` 接口。

COM1 改为 115200、8 数据位、无校验、1 停止位，使用 8192 字节发送环与
有界的非阻塞发送。串口忙时不等待；队列满会丢弃新串口字节，内核日志环及
屏幕输出继续。实际串口终端需要使用新波特率。

`make test-scroll` 启动快照 QEMU，运行 `scrolltest.elf` 连续输出 2048 行，
检查全部串口行、末尾文字像素、光标恢复和后续 shell 输入。相同 256 MiB、
1280×800 QEMU 配置下，本轮新旧对照的墙钟时间为 **35.730 秒 → 0.506 秒**，
约 **70 倍**。墙钟包含程序启动及串口发送；PIT 时间在中断被屏蔽时会少计，
不作为吞吐量对照。此结果是模拟器测量，实机速度需重新写入镜像后确认。

记录与截图在 `build/console-scroll-before/`、`build/console-scroll-after/`。
`make test-fbcon` 覆盖彩色文字、批量输出、边缘、图形回退和光标；
`make test-serial` 覆盖 UART 忙碌、FIFO、队列满和恢复，两者通过 ASan/UBSan。
更新镜像也通过 256 MiB USB 系统查询、热插拔及 RAM ext2 读写回归，记录位于
`build/console-scroll-system/`。

## 内核 shell 退格与编辑

内核 shell（`Kernel:/> `）的退格现在删除光标前一个字符，并将光标准确移回
删除处。重画后续文字使用不擦除字符的光标移动，保留行中编辑和跨行文字。
左右键限制在当前输入范围内；上下键替换整条输入，包括光标右侧的文字；
从行中按回车会执行完整命令。TTY 行输入也修正了同类退格和重画问题。

`make test-shell-edit` 用生产 shell/TTY 编辑代码及 framebuffer 控制台，
比较完整屏幕和光标像素，覆盖 28 个用例，并启用 ASan/UBSan。
`make test-kernel-shell` 启动 EFI 镜像，退出用户 shell 后分别通过 USB 和
PS/2 检查内核 shell，截图与日志保存到 `build/kernel-shell/`。
更新后的镜像已通过 256 MiB QEMU 的 USB 和 PS/2 验证，各完成 17 项
文字与光标像素检查，包括跨行退格和从行中提交完整命令。
