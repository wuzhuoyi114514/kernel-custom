# AkaOS 系统说明

第四阶段的原生 x86-64 系统是当前最高开发优先级。内核、驱动、init、登录、网络、包管理和桌面功能优先在此路径开发与验证。直接执行 `make` 会构建第四阶段镜像，主要系统回归为 `make test-stage4`。

| 命令 | 启动方式 |
|---|---|
| `make run`、`make run-stage4` | 第四阶段，UEFI USB 启动盘和独立 NVMe 持久根盘，默认 512 MiB 内存、4 核 |
| `make runreal` | 第四阶段，q35、关闭 PS/2，USB 启动盘、USB 持久根盘与 USB 键鼠，默认 4608 MiB 内存、4 核 |
| `make stage4-usb-image` | 生成第四阶段单盘镜像 `build/stage4/akaos-stage4-usb.img`，含 EFI 分区和独立的持久根分区 |
| `make runusb DEVICE=/dev/sdX` | 将第四阶段镜像写入指定 USB 整盘，**覆盖目标盘原有数据**。详见 [实机启动说明](UEFI.md#第四阶段单-u-盘启动) |
| `make runuefi` | i386 UEFI 内存根与原生 Shell |
| `make runuefi64` | 精简 x86-64 UEFI 内存根与原生 Shell |

两个默认启动入口共用 `S4_ROOT`，首次运行创建持久根盘，后续启动保留账号和用户文件。`RAM64`、`SMP64` 控制 `make run` 的内存和核数，`REAL_MEM`、`SMP64` 控制 `make runreal`。无图形环境可用 `make run S4_GRAPHICS='-vga std -display none'` 或 `make runreal REAL_DISPLAY='-display none'`。第四阶段首次启动要求设置 root 和 user 的密码，之后登录进入 Shell，可运行 `desktop` 打开桌面。

第四阶段提供本地用户管理命令，共用 `/etc/passwd`、`/etc/shadow` 和 `/etc/group`。新账户的密码默认锁定，root 通过 `passwd 用户名` 设置密码后即可登录。密码至少 8 个字符，保存为带随机盐的 SHA-512 crypt 哈希。`login`、`passwd`、`su` 和 `sudo` 从控制台读取密码并关闭回显。

| 命令 | 行为 |
|---|---|
| `useradd -m -G sudo alice` | 创建用户和同名主组，建立权限为 0700 的主目录，加入 sudo 附加组 |
| `useradd -u 1200 -g user -d /home/alice -s /bin/bash alice` | 指定 UID、已有主组、主目录和 Shell，UID 范围为 1000 至 65534 |
| `userdel [-r] alice` | 删除账户、密码和组成员记录，清理不再使用的同名主组，`-r` 同时递归删除 `/home` 下属于该用户且未共用的主目录 |
| `passwd [alice]` | root 可设置任意账户密码，普通用户修改自己的密码前须验证当前密码 |
| `passwd -l alice`、`passwd -u alice` | root 锁定或解锁密码，尚未设置密码的账户不能直接解锁 |
| `su [-] [-c 命令] [-s Shell] [alice]` | 使用目标用户密码切换身份，root 免验证，`-` 同时切换主目录并设置登录 Shell 的 argv[0] |
| `sudo [-n] [-u alice] 命令 参数` | 按 sudoers 授权，以调用者自己的密码验证，`-n` 在需要密码时直接失败 |
| `groups [alice ...]` | 无参数时查询进程当前有效主组及附加组，有参数时读取账户组配置 |

`useradd` 和 `userdel` 需要 root。`passwd`、`su`、`sudo` 在镜像中以 root 所有、04755 模式安装。默认 `/etc/sudoers` 允许 root 和 sudo 组运行所有命令，初始 user 账户不属于 sudo 组。支持的规则形式为 `用户名 ALL=(ALL:ALL) ALL` 或 `%组名 ALL=(ALL) ALL`。当前不支持命令白名单、NOPASSWD、include 和认证缓存，匹配到不支持的规则会拒绝授权。`su` 和 `sudo` 重建命令环境并重新装载目标账户的附加组。

x86-64 内核区分 real、effective、saved UID/GID，支持 `setuid`、`setgid`、`setreuid`、`setregid`、`setresuid`、`setresgid`、`getresuid`、`getresgid`、`getgroups` 和 `setgroups`。最多保留 32 个附加组。exec 应用 ELF 文件的 setuid/setgid 位，更新 saved ID，并传递 AT_UID、AT_EUID、AT_GID、AT_EGID、AT_SECURE，使 glibc 安全加载模式过滤 LD_PRELOAD 等环境变量。修改文件所有者或由普通用户写入、截断文件时清除相应 set-ID 位。

账户写入使用 `/etc/.pwd.lock` 排斥并发修改，通过私有临时文件和 rename 发布，shadow 保持 root 所有、0600 模式。多文件更新失败时会尝试恢复原内容，突然断电不保证跨文件事务原子性，进程被强制终止后可能需要 root 检查并删除遗留锁文件。当前不使用 PAM/NSS 或实现密码有效期策略，删除用户不会终止其已运行进程。

`make run` 和 `make runreal` 的持久根升级会安装这些命令并保留已有账户与 sudoers 配置。`make test-stage4` 在 NVMe 和 USB 临时根上验证账户操作、密码回显、授权拒绝、身份切换、附加组隔离和重启后登录，并用专用 Linux ABI 探针检查 saved ID、set-ID 权限与安全加载模式。

## 内核启动参数

第四阶段的 `make run`、`make runreal`、`make runusb` 和镜像构建目标都接受 `CMDLINE`。参数改变后，下一次构建会更新对应的启动镜像，无需 `make clean`。

```sh
make run CMDLINE='quiet'
make runreal CMDLINE='init=/bin/sh quiet'
make stage4-usb-image CMDLINE='init=/sbin/init root=/dev/usb0 quiet'
```

优先使用 `CMDLINE`，其次是命令行简写 `init=/bin/sh`，再读取仓库根目录的 `cmdline.txt`。可用 `CMDLINE_FILE=路径` 改选配置文件。文件只写一行参数，例如 `init=/sbin/init quiet`。不提供配置时默认启动 `/sbin/init`。**`init=/bin/sh` 会跳过登录，直接进入 root 维护 Shell**，请避免将此配置留在日常使用的启动盘上。

未指定 `root=` 时，`make run` 补上 `root=/dev/nvme0n1`，`make runreal` 和单 U 盘镜像补上 `root=/dev/usb0`。显式的 `root=` 会保留。`S4_ROOT` 选择宿主机上的磁盘文件，`root=` 选择内核要挂载的设备。启动后用 `cat /proc/cmdline` 查看内核收到的参数，用 `cat /proc/mounts` 查看实际挂载的根盘。

`quiet` 和 `boot_silent` 隐藏屏幕上的内核启动日志，串口、panic 画面和用户程序输出仍然可见。其他未识别的参数会出现在 `/proc/cmdline`，不会改变内核行为。完整参数含自动补上的根盘参数最多为 2047 个 ASCII 字节。所有用户都能读取该文件，请勿在启动参数中填写密码。

## 第四阶段的验证范围

`make test-stage4` 在临时磁盘上检查单 U 盘启动、独立 NVMe 与 USB 根盘、旧盘升级、PID 1、登录、权限和重启持久化。还会验证 systemd 风格启动日志、常用 GNU 工具（`sed`、`awk`、`diff`、`md5sum`、`tar`、`gzip` 等）、RTL8139 与 E1000 的 DHCP 和 ping、AC’97 播放波形、本地软件包安装与升级，以及桌面客户端的键鼠输入和文件保存。Wi-Fi 测试使用模拟的 ESP-AT 串口对端，未连接无线网络。

`make test-stage4-cmdline` 直接检查三个临时镜像中 EFI 分区的启动参数，覆盖参数优先级、显式根盘、配置文件变化和增量构建。系统和 panic 回归固定使用默认启动参数，避免本地维护配置影响测试。

`make test-stage4-usb` 只运行单 U 盘回归。`make test-stage4-gl` 另用宿主机的 DRM 渲染节点验证 VirGL 图像缩放、读回和桌面交互，默认节点为 `/dev/dri/renderD128`，可用 `S4_RENDER` 改选。普通图形回归使用 GOP。串口日志和截图分别保存在 `build/stage4/test/` 和 `build/stage4/test-gl/`。

## 内核崩溃画面

出现 `Kernel panic` 时，请在重启前拍下画面。第四阶段加载 init 失败时会显示启动路径、实际挂载的根盘和错误码。内核异常会显示异常向量、指令地址和错误码，缺页异常还会显示 `CR2` 中的故障地址。屏幕空间不足时，长字段以 `...` 结尾，可从 COM1 串口（115200，8N1）查看完整内容。x86-64 在图形初始化前仅输出串口日志，i386 还可使用 VGA 文本模式。

`make test-panic` 从第四阶段种子创建临时 NVMe 根盘，在副本中移除 `/sbin/init`，然后通过 QEMU 检查报错和画面。截图保存在 `build/panic-test/panic.ppm`，串口记录保存在 `build/panic-test/panic.log`。测试不会修改持久根盘。

## PID 1 与服务管理

i386 和 x86-64 默认通过原生静态程序 `/sbin/init` 启动。它作为 PID 1 常驻，按 `/etc/inittab` 启动服务，回收退出的子进程和托管的孤儿进程。空闲时通过内核定时等待阻塞，每 100 ms 最多检查一次服务和管理请求。

启动和服务变化使用近似 systemd 的纯文本状态行，串口和屏幕内容一致：

```text
AkaOS init started as PID 1
Welcome to AkaOS 0.1 x86_64!
[  OK  ] Finished boot (/bin/sh /etc/rcS).
[  OK  ] Reached target Basic System.
[  OK  ] Started console (/bin/sh).
[  OK  ] Reached target Multi-User System.
AkaOS boot completed in 0.130s.
```

服务成功退出显示 `[  OK  ] Finished`，停止显示 `Stopped`，失败显示 `[FAILED] Failed ... (status N).`，自动重启显示 `Scheduled restart ... in Ns.`。关机会先停止服务并输出 `Reached target Shutdown.`，随后打印原有的 `init: rebooting` 或 `init: powering off`。帧缓冲文本模式不渲染 ANSI 颜色，因此状态标签使用固定宽度的中括号文本。`quiet` 或 `boot_silent` 启动参数隐藏启动欢迎、服务状态行和完成行；PID 1 起始行、关机进度和电源操作结果仍会输出。

精简镜像默认启动 `/bin/sh`，第四阶段镜像启动 `/usr/bin/login`。登录成功后 login 直接执行用户 Shell，退出时由 init 再次启动 login。x86-64 保留 UID/GID 权限和登录会话后台任务清理。i386 当前没有用户身份隔离。

`/etc/inittab` 使用 `ID::动作:/绝对路径 参数`。ID 最长 31 字节，命令最长 255 字节，最多 16 项配置。

| 动作 | 行为 |
|---|---|
| `sysinit` | 开机顺序执行，单项最多等待 10 秒，然后终止超时进程 |
| `once` | 启动一次，退出后保留结果 |
| `respawn` | 退出后重新启动，连续快速失败按 2、4、8、16、32 秒退避 |
| `shutdown` | 停止服务后顺序执行，单项最多等待 10 秒 |

默认启动脚本为 `/etc/rcS`，关机脚本为 `/etc/rc.shutdown`。命令按空格和制表符拆分，最多 23 个参数。需要引号、管道或重定向时，将内容写入脚本并配置 `/bin/sh /etc/脚本名`。当前不实现运行级别、服务依赖图或 systemd unit。

```sh
initctl status
initctl reload
initctl restart console
initctl stop 服务ID
initctl start 服务ID
reboot
poweroff
```

`initctl status` 读取 `/run/init.status`，显示服务 PID、状态、重启次数和最近退出码。其他命令提交异步请求，完成后可再次查看状态。重载保留未变更的服务，对变更或移除的服务先发出终止请求，3 秒后强制结束。x86-64 的 Linux 服务可处理 SIGTERM，原生服务使用内核终止路径。服务后代继承所属服务标记，重新托管到 PID 1 后仍可随服务一同清理。非法配置会保留旧配置。

关机和重启由 PID 1 停止服务、回收子进程、执行关机脚本并同步文件系统后发起。x86-64 只有 root 可以提交管理请求。`init=/bin/sh` 保留维护启动方式。旧的输入、内核 Shell 和 ACPI 回归显式使用维护方式。

`make test-init` 在临时 SATA 根盘上验证两个架构的 PID 1、启动脚本、活孤儿和僵尸孤儿回收、Shell 重启、服务退避、停止和启动、配置重载、关机脚本、真实重启、持久化和关机后的 `e2fsck`。日志保存在 `build/init-test/`。它不会写入 `a.img`、`b.img` 或已有持久盘。

## AkaOS 名称与旧镜像

新生成的镜像使用 `akaos-efi.img`、`akaos64-efi.img` 和 `akaos.iso`，系统配置、启动画面、原生 `uname` 和桌面显示 AkaOS。Linux 兼容层保留 `uname` 的 Linux 系统类型，其主机名和版本标识使用 AkaOS。

新 ext2 卷标为 AKAOS，内核及镜像工具继续接受旧卷标 ANTIGRAVITY。默认持久盘优先选用已有的 akaos 镜像，否则复用对应的 antigravity 镜像。

make run、make runreal 和 make run-stage4 在启动前检查持久盘中的 init、initctl、Shell、login、用户管理命令和 Wayland 桌面运行环境，与当前种子不同时更新，并补齐缺失的 /etc/inittab、/etc/rcS 和 /etc/rc.shutdown。已有的服务配置、启动脚本、账号、密码和用户文件保留。更新在临时副本上执行并通过文件系统检查后替换原盘。完整原盘保存在同目录的“根盘文件名.pre-init.bak”，后续备份加数字后缀。程序和配置均无需更新时不改写根盘。QEMU 使用中的盘会拒绝迁移。桌面升级使用种子中生成的 `/etc/wayland.files` 安装客户端和匹配的运行库，其他新增 GNU 工具仍需新镜像。

仅运行 make stage4-image 会重建启动盘和种子，不修改已有持久盘。手动启动 QEMU 前可执行以下命令，将最后的路径换成实际根盘。其他架构的旧持久盘也可使用对应架构的种子安装 init，架构必须一致。

    python3 tools/mk_efi_image.py persistent --upgrade-init --rootfs build/stage4/seed.img --output 根盘路径

以下回归验证旧盘迁移、备份、账号和配置保留、重复运行、PID 1 托管登录、退出后重新登录以及关机。完整 make test-stage4 同样覆盖迁移流程。

    python3 -B tools/test_stage4.py build/stage4 --upgrade-only

## 第二阶段的原生 x86_64 系统

用 `make runuefi64` 启动精简的 64 位内核和 Shell，默认分配 512 MiB 内存和 4 个虚拟 CPU。需要精简系统持久化时用 `make run-persistent64`。日常开发使用第四阶段的 `make run` 或 `make runreal`。`make efi`、`make runuefi` 和 `make run-persistent` 使用 i386，本文后续的 i386 兼容章节描述该版本。

```sh
make kernel64 user64
make efi64
make runuefi64 RAM64=4608 SMP64=4
make run-persistent64 RAM64=4608 SMP64=4
make test-stage2
```

`make efi64` 生成 `akaos64-efi.img`。固件先将其中的 ext2 模块装入内存。默认根目录的修改会在关机后丢失。持久化模式从 USB 镜像启动，用独立的虚拟 SATA 盘 `akaos64-root.img` 挂载根目录。首次运行创建种子盘，后续构建保留已有数据和程序。可用 `PERSISTENT64_ROOT` 指向另一个镜像文件。请将 32 位和 64 位根盘分开保存，两者的可执行文件使用不同 ABI。

登录后工作目录为 `/root`。可用 PS/2、USB 键盘或 COM1 操作。支持 Shell 管道、后台任务、重定向、配置文件、文件命令和 `edit`。下面这些命令可查看实际运行情况。

```sh
uname -a
ps
free
input
cat /proc/mounts
cat /proc/cpuinfo
cat /proc/vmstat
stage2
stage2 large
stage2 faults
```

### 内核实现与边界

| 功能 | 实现 |
|---|---|
| 引导和地址空间 | UEFI 传入完整 64 位内存图、GOP、RSDP 和 ext2 模块。内核接管四级页表、GDT、IDT、TSS 及中断。每个进程拥有独立用户映射，原生静态 ELF64 在 ring 3 运行，原生程序的用户虚拟地址从 512 GiB 开始。 |
| 物理内存和堆 | 每个可用 EFI 区域单独保存页引用计数。4 KiB 页分配优先取高地址，兼容旧驱动的 DMA 页分配限制在 4 GiB 以下。直接映射上限为 512 GiB，受 CPU 物理地址位宽限制。小对象分级分配，大对象使用连续页，空闲堆页归还物理分配器。 |
| 按需分页 | 栈、未初始化的 BSS、`brk` 和私有匿名 `mmap` 按首次访问分配零页。ELF 文件页也在首次访问时从 ext2 读入。支持部分 `munmap` 和堆收缩，回收空页表。无交换分区。 |
| 写时复制 | `fork` 复制页表，父子共享带引用计数的数据页。用户写入和系统调用向用户缓冲区写入都执行 COW。修改映射时通过 IPI 让相关 CPU 刷新 TLB，再回收旧页。 |
| 多线程 | `include/thread64.h` 提供 `thread_create`、`thread_join`、`gettid`、`getcpu` 和 `sched_info`。线程共享地址空间、工作目录和描述符，各自拥有 1 MiB 虚拟栈、保护页和独立的寄存器、x87、SSE 状态。线程入口返回值由 join 收取。 |
| SMP 与调度 | 从 ACPI MADT 发现 CPU，通过 INIT/SIPI 启动其他核。每核使用独立的内核栈和 100 Hz LAPIC 定时器。全局 FIFO 就绪队列按 3 个时钟滴答轮转，支持主动让出、睡眠、等待子进程、线程回收以及输入和管道阻塞。空闲核执行 `hlt`。 |

内核最多管理 16 个 xAPIC CPU 和 128 个任务。用户代码可跨核并行，内核通过一把锁串行处理共享状态和系统调用。原生程序仅允许单线程进程的主线程执行 `fork` 和 `execve`。原生调用继续使用 `int 0x80`，指针参数和返回地址保留 64 位宽度。现有 Linux i386 BusyBox、网络和桌面仍通过 32 位镜像使用。

### 如何验证第二阶段

`make test-stage2` 运行 QEMU q35 与 OVMF，日志和截图保存在 `build/x86_64/tests/`。测试用临时副本验证持久化，不写入用户的持久盘、`a.img` 或 `b.img`。

- 256 MiB 单核和双核测试使用 4 MiB 匿名映射。4608 MiB 四核测试要求实际分配到 4 GiB 以上的物理页，并逐页写入、读回和释放 144 MiB。手动执行 `stage2 large` 时请为虚拟机留足内存。
- `stage2` 从用户态检查 COW、内核写回、线程返回值、独立栈、SSE 上下文、定时抢占、同址重新映射、堆收缩和 20 轮管道与进程回收。每个 CPU 都必须实际运行用户线程。四核时 10 个工作线程报告 `cpumask=f`。
- `stage2 faults` 故意让三个子进程分别写只读页、读已取消的映射和执行 NX 页。预期串口出现三条 `user exception=14`，父进程收取退出码 139 后继续执行。
- 另一次测试关闭 i8042，经 xHCI 启动并使用 USB 键盘，在 SATA 根盘执行文件操作。退出 QEMU 后重新启动，读回数据，并用 `e2fsck -fn` 检查元数据。

## 第三阶段的 Linux x86_64 兼容层

运行 `make run-stage3` 进入第三阶段原生 64 位 Shell。启动盘为 `build/x86_64/linux-efi.img`，Linux 程序和依赖放在独立的 192 MiB SATA 根盘 `build/x86_64/linux.img`。两块盘都使用 QEMU 快照，退出后丢弃修改。此入口用于 Linux ABI 的单独验证，第四阶段的默认入口为 `make run`。

```sh
make stage3-image
make run-stage3
make test-stage3
```

进入系统后工作目录为 `/root`。直接输入 `bash` 启动交互式 GNU Bash，用 `exit` 回到原生 Shell。原生命令和 Linux 命令可以共用管道。与内置命令重名时，用完整路径选择 GNU 版本。

```sh
stage3
/usr/bin/ls -1 /root
bash -c 'printf "c\na\nb\n" | sort | head -2'
python3 demo.py
gcc hello.c -o /tmp/hello
/tmp/hello
```

`stage3` 应打印 `stage3 PASS`。排序管道依次输出 `a` 和 `b`。Python 脚本通过 `math` 和 `json` 输出 7 的阶乘 5040。GCC 在虚拟机内读取含 `stdio.h` 的 C 源文件，调用 `cc1`、`as`、`collect2` 和 `ld` 生成可执行文件，运行后输出 `GCC result 42`。

镜像还带有常用的 GNU 工具，可直接在原生 Shell 或管道中使用：

- 文本处理：`sed`、`awk`、`diff`、`cmp`、`nl`、`paste`、`join`、`comm`、`fold`、`split`、`tee`、`xargs`、`shuf`、`truncate`
- 文件与路径：`stat`、`chmod`、`chown`、`basename`、`dirname`、`realpath`、`readlink`、`du`、`dd`、`mktemp`、`tree`
- 校验与编码：`md5sum`、`sha1sum`、`sha256sum`、`od`、`hexdump`、`base64`
- 归档与压缩：`tar`、`gzip`、`bzip2`、`xz`
- 其他：`expr`、`yes`、`timeout`、`nproc`、`printenv`、`kill`

`sed -i`、`tar -cf/-xf`、`gzip`/`bzip2`/`xz` 对文件而不是仅标准输入进行操作，依赖 `chmod`、`chown`、`fchmodat`、`fchownat` 和 `utimensat` 元数据调用。与原生 `/bin` 命令同名的程序（如 `cat`、`cp`、`rm`、`mkdir`）仍优先使用原生版本；需要 GNU 行为时请使用 `/usr/bin/名称`。

### 构建依赖与验证

`tools/mk_linux64.py` 从本机复制 x86-64 glibc 程序、动态解释器、依赖库、选定的 Python 标准库和 C 开发文件。构建不下载发行版镜像。需要本机有 `/usr/bin/bash`、GNU Coreutils、`/usr/bin/python3`、GCC、binutils、glibc 开发头、`ldd` 及原有 EFI 和 ext2 构建工具。使用与 `/usr/bin/python3` 一致的系统 Python 构建。本次在 Arch Linux 上验证了 Bash 5.3.20、Coreutils 9.12、Python 3.14.10 和 GCC 16.2.1。宿主机升级后可用 `make -B stage3-image` 重建，其他发行版的安装路径、动态库和工具链布局可能需要调整。生成的镜像包含宿主机软件，仅作本地测试。

`make test-stage3` 在临时根盘副本上启动 QEMU q35、OVMF 和 512 MiB RAM。单核和四核各运行两轮 `tools/stage3.c` 编译的 glibc 程序。四核还检查 Bash 交互、信号陷阱、管道和重定向，运行 GNU `ls`、`sort`、`head`、`cat`，并验证 `sed`、`awk`、`diff`、`md5sum`、`chmod`/`chown`、`tar` 和 `gzip` 管道，执行 Python 脚本和线程，编译、链接并运行 C 程序。脚本检查退出码、输出以及关机后的 `e2fsck -fn`。串口日志位于 `build/x86_64/tests/linux/`。

### 兼容范围

| 功能 | 当前覆盖 |
|---|---|
| ELF64 与内存 | `ET_EXEC` 的低地址窗口为 4 至 64 MiB，`ET_DYN` 主程序从 512 GiB 开始。支持 `PT_INTERP`、辅助向量、按需文件映射、私有匿名映射、固定映射、`mprotect`、`munmap` 和 COW。解释器按 ELF 中的绝对路径加载。 |
| 系统调用 | `kernel64/linux64.h` 列出已分派的调用号。Linux 程序使用 `syscall`，每个 CPU 单独切换栈。文件接口包括 `openat`、`statx`、向量 I/O、目录遍历、终端查询、管道和执行时关闭描述符，并支持 `chmod`、`chown`、`fchmodat`、`fchownat`、`utimensat` 等元数据更新。未实现的调用返回 `-ENOSYS`。 |
| 信号 | 支持处理函数、线程掩码、待处理信号、备用栈、`rt_sigreturn`、进程和线程投递、`SIGCHLD`、`SIGPIPE`、定时闹钟及用户异常。测试包含捕获 `SIGSEGV`、恢复页面权限并继续执行。 |
| pthread 与 futex | glibc 使用 `clone`、FS 基址、线程 ID 清除和等待唤醒。测试覆盖 TLS、互斥锁、条件变量、join、持有健壮互斥锁的线程退出、超时和比较失败。支持进程内 `WAIT`、`WAKE` 以及位集变体。 |
| 事件等待 | 支持 `poll`、`ppoll`、`select`、`pselect6` 和 epoll 系列。epoll 监视管道和终端，支持水平触发、边沿触发、单次通知、重新启用和关闭通知。时间精度为 10 ms。 |

这是经上述程序验证的 Linux 用户态 ABI 子集。当前使用固定布局，最多 128 个任务、每进程 256 个描述符，支持本地多用户身份。`execve` 要求只有主线程存活，`vfork` 使用写时复制。Linux 本地流套接字支持 Wayland 所需的描述符传递和事件等待，memfd 和普通 ext2 文件支持可写共享映射、`msync` 与映射期间的截断保护。文件锁支持 `fcntl` 的进程级区间锁，`eventfd` 可用于 poll/epoll，IPv4 套接字接口仍为子集。进程间 futex、完整实时信号队列和完整终端作业控制尚未实现。无硬件随机数时的计时器回退不适合生成密钥。镜像只带部分 Coreutils、Python 扩展和 C 头文件，尚未在物理机上验证。

第四阶段镜像还安装宿主机的 `sqlite3`、`curl` 和 `git` 及其动态库。`python3` 包含 HTTP 服务所需的 IDNA codec。`tools/apps_abi.c` 探针在 `make test-stage4` 中验证 `fsync`/`fdatasync` 错误码、稀疏文件和缩小 `ftruncate`、文件 `MAP_SHARED`、`fcntl` 区间锁、`eventfd` 以及 UDP 的 `getsockname`、`getsockopt`、`sendto`、`recvfrom` 和 poll。

## 根文件系统

本节描述 i386 根文件系统。用 `make runuefi` 启动后，Shell 的初始工作目录是 `/`。输入 `cd` 或 `cd ~` 回到 `/root`。默认第四阶段会先进入登录界面，登录后位于对应用户的主目录。

```sh
ls /
ls /usr/bin
which sh ps init hello
cat /etc/os-release
cd
pwd
echo hello > notes
cat ~/notes
```

| 目录 | 用途 |
|---|---|
| `/bin`、`/sbin` | Shell、`ps`、`uname`、`dmesg` 等基础工具和 `/sbin/init` |
| `/usr/bin`、`/usr/local/bin` | 原生应用与测试程序、额外打包的 Linux 程序 |
| `/etc` | 系统标识、主机名、主机表和 root 用户与组的基本信息，来自仓库的 `rootfs/etc/` |
| `/dev`、`/proc` | 内核挂载的设备文件和实时系统信息 |
| `/home`、`/root` | 用户主目录的父目录和当前 root 用户的主目录 |
| `/lib`、`/usr/lib` | 运行库目录，按构建选项安装 i386 解释器和共享库 |
| `/run`、`/tmp`、`/var` | 运行时文件、临时文件、日志和其他可变数据 |
| `/boot`、`/sys`、`/media`、`/mnt`、`/opt`、`/srv` | 预留目录。内核和根镜像位于 EFI 分区，当前没有挂载 sysfs |

默认 `PATH` 为 `/bin:/usr/bin:/sbin:/usr/sbin:/usr/local/bin:/usr/local/sbin`。
用 `./程序名` 运行当前目录中的文件。Shell 也接受 `hello.elf` 等旧命令名。
带斜杠的命令和 `execve` 使用实际文件路径，例如 `/usr/bin/hello`。
启动参数和内核 Shell 兼容旧的 `/sh.elf`、`/desktop.elf` 和 `/init` 等路径。

默认 UEFI 启动使用内存中的 ext2 镜像，重启会丢失改动。镜像中 `/root` 的模式为 `0700`，
`/tmp` 和 `/var/tmp` 为 `1777`。当前内核未实现多用户登录和按用户检查访问权限。
`make test-rootfs` 在 QEMU 中检查目录、挂载点、命令查找、Tab 补全和嵌套目录读写。
`a.img` 是本地 i386 磁盘。首次运行 `make runbios`、`make runiso` 或默认的 `make user-install` 时，若磁盘不存在，构建工具会用 i386 根镜像创建它。
旧式 BIOS 磁盘可用 `make user-install` 更新。此命令会替换 `a.img` 中对应的旧程序，
保留已有的 `/etc` 配置和无关文件，可通过 `USER_IMAGE=路径` 指定其他 ext2 镜像。

## 持久化根文件系统

在宿主机执行 `make run-persistent`。第一次启动会从当前根镜像创建 16 MiB 的
`akaos-root.img`，QEMU 将它接到虚拟 SATA 控制器。下次启动复用同一个文件。
启动盘和 OVMF 变量用快照，根盘直接写入。`make efi` 和 `make clean` 都会保留这个根盘。
可以用 `PERSISTENT_ROOT=其他文件.img` 指定独立的实验盘。

进入用户 Shell 后可用下面的命令验证持久化。

```sh
cat /proc/mounts
echo saved > /root/notes
reboot
```

重新看到提示符后执行 `cat /root/notes`，应读到 `saved`。`/proc/mounts` 中的
`/dev/sda / ext2 rw` 表示磁盘根，`bootram / ext2 rw` 表示易失的内存根。
`sync` 主动刷盘。关闭最后一个可写文件描述符、重命名、删除、关机和重启也会刷盘。
本实现没有文件系统日志，直接断电仍可能损坏数据。应使用 `shutdown` 或 `reboot`。

后续构建只更新启动内核和内置的备用根镜像。需要更新旧根盘上的原生程序时，先关闭
QEMU 并备份镜像，再运行 `make user-install USER_IMAGE=akaos-root.img`。
该命令会保留已有的 `/etc` 文件。不要同时从多个虚拟机或宿主程序写入同一镜像。

## 文件命令和编辑器

```sh
cd
mkdir work
touch work/notes.txt
echo hello > work/notes.txt
cp -r work backup
mv backup/notes.txt backup/saved.txt
find backup -type f -name '*.txt'
grep -in hello backup/saved.txt
cat work/notes.txt | grep hello
edit work/notes.txt
rm backup/saved.txt
rm -d backup
```

- `cp` 和 `mv` 支持多个源文件和目录目标。`cp -r` 递归复制目录。`mv` 使用同一文件系统内的重命名，跨挂载点会报错。
- `rm -d` 删除空目录，`rm -r` 递归删除，`-f` 忽略缺失的文件。不能删除挂载点、正在使用的工作目录或仍有打开描述符的文件。
- `touch` 创建空文件或更新时间戳，`-c` 跳过不存在的文件。`find` 支持多个起点、`-type f|d` 和 `-name` 通配符。建议给模式加引号。
- `grep` 使用固定字符串，支持 `-F`、`-i`、`-n`、`-v`、`-c`、`-q` 和标准输入。单行上限 64 KiB。匹配、无匹配和错误分别返回 0、1、2。
- `edit 文件` 编辑最多 64 KiB 的 ASCII 文本。方向键移动，Enter 换行，Backspace 向前删除，Ctrl+D 删除光标处字符，Ctrl+A/E 跳到行首或行尾。Ctrl+O 保存，Ctrl+X 退出。未保存时再次按 Ctrl+X 才会放弃修改。
- `cp` 和 `edit` 在目标目录独占创建临时文件，完整写入并关闭后再重命名。需要足够的额外空间。新文件模式为 `0644`，替换时不会保留旧文件的权限和硬链接关系。

当前目录项名称最长 31 字节，规范化后的绝对路径最长 127 字节。ext2 写入支持普通文件的直接块、一级和二级间接块。目录修改限于 12 个直接块。

## 系统配置

构建镜像时将 `rootfs/etc/` 复制到 `/etc`。交互式 `/bin/sh` 执行 `/etc/profile` 后显示
`/etc/motd`。脚本和 `sh -c` 跳过这两步。可以修改 `PATH`、`HOME`、`EDITOR`、
`TMPDIR` 等变量，再启动交互 Shell 使其生效。`/etc/shells` 列出原生 Shell。
`/etc/fstab` 记录预期布局，实际挂载由启动参数和内核决定，以 `/proc/mounts` 为准。

## 使用 Shell

默认启动的 `/bin/sh` 支持交互输入、`sh -c '命令'`、`sh 文件 参数...` 和从标准输入读取脚本。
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

## 验证 BusyBox 和第一阶段

```sh
make test-stage1
make test-busybox
make runuefi LINUX_ELFS=build/stage1/busybox
```

`make busybox` 首次使用 `curl` 获取 BusyBox 1.35.0 i686 musl 静态程序，并用
`sha256sum` 核对固定摘要。后续复用 `build/stage1/busybox`。普通构建离线可用。
`make test-busybox` 在内存根中运行 `busybox echo`、`uname -m`、`cat`、`ls` 和 `grep`。
只验证了这些子命令，其他功能仍取决于 Linux i386 兼容层。

`make test-stage1` 包含同一组 BusyBox 测试，并在临时 SATA 根盘上检查六个原生命令、
编辑器按键与光标像素、保存失败、配置和重启。离开 QEMU 后执行 `e2fsck -fn`，
再用 `debugfs` 读出跨块组复制的大文件并逐字节比对。串口记录和截图在
`build/stage1/test/`，测试不会挂载日常使用的持久化根盘。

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
`Linux libc OK check AkaOS 0.1 i386`。

使用自己的程序时，把路径按空格分隔传给 `LINUX_ELFS`，镜像中保留文件名，
放在 `/usr/local/bin`。用 `make runuefi` 时也要带上这些选项，因为它会重新构建 i386 镜像。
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
i386 兼容层尚不支持 Linux ELF64、多线程、完整的信号处理和共享文件映射。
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

## 用户态 DRM 运行时

第四阶段提供独立的实验性显示路径。宿主机需要能运行 `pkg-config --cflags libdrm`。用默认的 `make run` 启动 QEMU Standard VGA，在文本控制台以 root 登录后运行

```sh
drm-run user /usr/bin/drm-demo
```

屏幕左右两半应显示深蓝色和薄荷绿色，控制台打印当前分辨率、`XRGB8888` 和目标用户的 UID。演示结束后用 `clear` 清屏。请在退出桌面后运行，内核控制台和桌面仍然共用这块显存。

### 设备租约与降权

XSCore 通过 [PCI 接口](include/aka_pci.h) 导出经过启动检查的设备窗口。`/dev/aka-pci` 的每个打开文件最多独占一个设备，进程内的 `dup` 共享租约。关闭控制 fd 后，已有 MMIO 映射仍然持有租约。最后一个 fd 和最后一段映射都释放后，其他进程才能接管。独占范围限于这个代理，控制台仍可能写显存。

- 打开、枚举、申请、建立映射、绑定或解绑中断、触发 EDU 测试中断都检查当前有效 UID，只有 root 可操作。降权后保留原映射权限。持有已绑定 EDU 控制 fd 的进程仍可确认该设备的待处理中断。
- MMIO 映射不可执行，也不能用 `mprotect` 更改权限。PCI 控制 fd 和映射均不随 `fork` 继承，成功 `exec` 时一律释放，即使清除了 `FD_CLOEXEC`。通过 `SCM_RIGHTS` 传递控制 fd 会返回 `EOPNOTSUPP`。
- [Bochs 驱动](stage4/drm/bochs.c) 只用 MMIO。它从 [QEMU Standard VGA](https://www.qemu.org/docs/master/specs/standard-vga.html) 的只读 BAR2 读取 DISPI 模式和行距，向 BAR0 写入像素。内核只映射与 GOP 基址相符的当前显示区域，长度按页向上取整。驱动不使用端口 I/O 或 `iopl`。
- `drm-run` 完成映射后关闭 PCI 控制 fd，加载目标账户的附加组，将真实、有效和保存的 UID/GID 切换到该账户，再设置 `PR_SET_NO_NEW_PRIVS`。Stage4 按进程保存此标志，同进程线程共享，子进程继承，`exec` 保留。设置后不能清除，执行文件的 setuid/setgid 位不再改变身份。运行时关闭多余 fd 后创建套接字对并启动客户端。

### 客户端协议

客户端从 `AKA_DRM_FD` 获取 Unix 流套接字。[协议](stage4/drm/protocol.h) 每次发送一个 40 字节请求并等待同样大小的回复。下表是[运行时](stage4/drm/runtime.c) 识别的全部命令。Linux DRM 命令号和参数结构用于这条 IPC，客户端不能直接向套接字发 DRM ioctl。

| 命令 | 行为与限制 |
|---|---|
| `AKA_DRM_MODE` | 私有查询，只返回当前宽高 |
| `DRM_IOCTL_GET_CAP` | 只接受 `DRM_CAP_DUMB_BUFFER`，其他能力返回 `-EINVAL` |
| `DRM_IOCTL_MODE_CREATE_DUMB` | 只接受当前分辨率、32 bpp、零 flags，单客户端最多一个缓冲区 |
| `DRM_IOCTL_MODE_MAP_DUMB` | 用 `SCM_RIGHTS` 返回禁止扩缩的 memfd，映射偏移为 0 |
| `DRM_IOCTL_MODE_ADDFB` | 一个旧式 XRGB8888 帧缓冲，深度 24，行距为宽度乘 4 |
| `DRM_IOCTL_MODE_DIRTYFB` | CPU 复制整帧到显存，不接受裁剪列表或标志 |
| `DRM_IOCTL_MODE_RMFB` | 移除帧缓冲 ID |
| `DRM_IOCTL_MODE_DESTROY_DUMB` | 释放运行时的缓冲引用，仍关联帧缓冲时返回 `-EBUSY` |

其他命令的回复状态为 `-ENOTTY`，包括 `SETCRTC`、`PAGE_FLIP`、`ATOMIC` 和 `ADDFB2`。当前没有通用 GEM、PRIME、fence、DRM master、输出管理或通用 `/dev/dri/card0`。客户端已取得的 memfd 和映射在服务退出后仍可使用，所有持有者释放引用后才回收内存。

### EDU 中断与回收

标准 VGA 没有 MSI。独立的 [QEMU EDU](https://www.qemu.org/docs/master/specs/edu.html) 用于验证中断。内核仅开放只读寄存器页，触发和确认通过专用 ioctl 完成。绑定要求计数为零的非信号量模式 eventfd。[用户态适配层](stage4/drm/linux.c) 用 `poll` 等待可读，非阻塞读取一次计数后调用一次处理函数。

收到有效 MSI 后，内核屏蔽 MSI，保持 INTx 禁用，并通知 eventfd。计数达到 `UINT64_MAX - 1` 时保持可读，不再累加。驱动应读取偏移 `0x24` 的锁存状态并用 `AKA_PCI_EDU_ACK` 确认。相同原因位会合并，无法从计数还原发生次数。未命中任何待处理位的确认返回 `EINVAL`。部分确认后仍有状态时重新通知，全部清除后才恢复 MSI。驱动不确认时中断保持屏蔽。解绑或租约释放会关闭 MSI 和总线主控、清空设备状态并解除路由，已排入旧 eventfd 的通知仍可读取。

### 验证范围

`make test-stage4-drm` 在临时 NVMe 根盘上运行 [ABI 探针](tools/drm_abi.c)。测试覆盖降权前后权限、set-ID 执行对照、分段解除映射、fork 和 exec 隔离、拒绝转交控制 fd、屏蔽期间 4096 次触发、部分及无效确认、计数饱和与恢复。设备持有者在中断待确认时分别被 SIGKILL 终止和因写只读 EDU 页触发 SIGSEGV。串口应仅出现一次来自 `/usr/bin/drm-abi` 的预期写保护故障。重领设备后检查状态清零和新旧 eventfd 的投递。

测试还在客户端持有映射时连续三轮强制终止 `drm-run`，检查断连、共享像素、重新申请和空闲内存变化。允许 1 MiB 波动，用于发现整帧泄漏。随后运行两次显示演示并校验 QMP 截图像素。日志和截图在 `build/stage4/test-drm/`。

当前只在 QEMU 验证。此路径独立于 Wayland、Hyprland 和 VirGL，不支持加载原版 Linux 内核模块。EDU 绑定期间为 MSI 写入启用总线主控，同页 DMA 寄存器始终禁止用户态写入。尚无通用 DMA 隔离。CPU 页表不能限制设备访存。接入可编程 DMA 设备前，需要用 IOMMU 限定设备可访问的页，或由可信组件独占 DMA 编程并验证地址、长度和缓冲区生命周期。

## Wayland 图形演示

第四阶段登录后运行 `desktop`。桌面 Terminal 可以启动 Linux `wayland-info`、`weston-simple-shm` 和 `wayland-demo`，支持标准本地套接字、共享内存绘制和键鼠输入。协议范围、限制、宿主构建依赖和验证方法见 [Wayland 桌面说明](WAYLAND.md#第四阶段-x86-64-桌面)。

在用户 Shell 输入 `compositor` 启动两个客户端。按 Tab 切换焦点，用方向键
移动窗口，也可以用鼠标左键拖动标题栏。按 Q 退出并返回 Shell。
在宿主机运行 `make run-wayland` 可以直接启动演示，此时退出会进入内核 Shell。
协议范围、共享内存接口和测试方法见 [WAYLAND.md](WAYLAND.md)。

## 系统查询与输入诊断

本轮在现有进程、文件描述符和 VFS 之上补充 Linux 风格的系统查询功能。
重新构建并启动 `akaos-efi.img` 后，可在 shell 直接运行：

```text
input
ps
uname -a
free
uptime
ls /proc
cat /proc/mounts
```

Shell 也能识别 `input.elf` 和 `ps.elf` 等旧命令名。外部命令可使用管道和重定向。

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
| USBController | 任一原生 USB 控制器运行时为 `running`，全部不可用时为 `unavailable` |
| UHCI / OHCI / EHCI / xHCI | 各类型正在运行的 PCI 主控制器数量，配套控制器各自计数 |
| USBKeyboards / USBMice | 所有运行中控制器上已启用的原生 HID 键盘和鼠标接口总数 |
| PS2Initialized | i8042 键盘路径初始化是否成功 |
| PS2Scancodes | 从 IRQ1 实际接受的扫描码字节数 |
| USBScancodes | USB 驱动注入键盘解码器的扫描码字节数 |
| USBError / USBDetail | 可用时列出控制器失败原因与详情 |
| USBPCI / USBMMIO | 一台控制器的 PCI 标识和 MMIO 地址，优先显示运行中的 xHCI，其次是第一台运行中的旧控制器。UHCI 使用 I/O 端口，MMIO 显示为零 |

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

这些系统工具使用 AkaOS 原生系统调用 ABI。Linux 程序也可通过兼容层读取 `/proc`。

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
