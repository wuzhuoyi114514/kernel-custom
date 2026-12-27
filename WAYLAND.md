# AkaOS 的 Wayland 桌面和演示

## 第四阶段 x86-64 桌面

运行 `make run`，登录后输入 `desktop`。程序坞可以打开或恢复终端、文件浏览器和笔记窗口。Tab 切换窗口，Esc 返回 Shell。终端逐条执行 Shell 命令，文件浏览器支持目录导航和文本预览，笔记按回车保存到 `notes.txt`。

登录后可在全屏控制台直接运行 `fish` 或 `zsh`，输入 `exit` 返回原生 Shell。桌面 Terminal 使用管道逐条执行命令，可运行 `fish -c 'echo hello'` 或 `zsh -c 'echo hello'`，暂不提供交互式伪终端。两处均支持常用的 ANSI 颜色、光标移动和擦除指令。内置 8×8 字体仅覆盖可打印 ASCII，其他 UTF-8 字符显示为 `?`。

`user/desktop64.c` 接受原生客户端和使用 libwayland-client 的 Linux x86-64 客户端。最多同时连接 8 个客户端，每个客户端支持一个 xdg 顶层窗口，内容区最大为 1024 × 768 像素。桌面提供版本 1 的 `wl_compositor`、`wl_shm`、`xdg_wm_base` 和 `wl_output`，`wl_seat` 支持至版本 5。共享内存支持 ARGB8888、XRGB8888、多缓冲区、帧回调和缓冲区释放。键盘提供自包含的 US XKB 映射，指针转发移动、按钮和滚轮。

第四阶段镜像包含未经修改的 `wayland-info`、`weston-simple-shm` 及其宿主运行库，另有使用标准 libwayland 和 libxkbcommon 的交互示例 `wayland-demo`。在桌面的 Terminal 窗口中执行以下命令，图形客户端在后台打开，可通过窗口标题栏的 X 关闭。

```sh
wayland-info
weston-simple-shm > /tmp/weston.log 2>&1 &
wayland-demo > /tmp/wayland-demo.log 2>&1 &
```

`wayland-demo` 的绿色内容区收到键盘输入后变为紫色，收到鼠标点击后变为橙色。桌面为其启动的程序设置 `WAYLAND_DISPLAY=/tmp/wayland-compositor-0` 和 `XDG_RUNTIME_DIR=/tmp`。从其他 Shell 连接时需显式设置这两个变量。套接字名称表按有效 UID 隔离，客户端与桌面须使用相同用户。

Linux 传输使用 `AF_UNIX/SOCK_STREAM`、`sendmsg/recvmsg` 和 `SCM_RIGHTS`，支持 iovec、短读写、`MSG_CMSG_CLOEXEC`、poll/epoll、断开通知及 `SO_PEERCRED`。memfd 可增长，最大为 16 MiB，支持 `ftruncate`、`fallocate`、共享和私有映射，以及 seal、shrink、grow 三种封印。当前拒绝传递本地套接字描述符，不实现完整的 Unix 套接字回收和 memfd 截断后 SIGBUS 语义。

当前覆盖使用 `wl_shm` 和上述协议的客户端。桌面尚未实现基于 EGL 的客户端窗口、dma-buf、子表面、弹出菜单、剪贴板、输入法和完整窗口缩放协议，GTK、Qt 与浏览器需要更多接口。每个连接最多保留 4 个共享内存池、8 个缓冲区和 8 个区域对象。

构建需要宿主机的 Wayland 开发文件、`wayland-scanner`、`wayland-protocols`、Weston 的 `weston-simple-shm`、libxkbcommon 和 XKB 数据。`wayland-info` 可选，缺少时桌面回归使用 `wayland-demo --globals` 枚举注册表。键盘映射在构建时编译，客户机无需 XKB 数据目录。`make run` 和 `make runreal` 的持久根升级会更新桌面、示例客户端及所需运行库，保留账户和用户文件。

`python3 -B tools/test_stage4.py build/stage4 --wayland-only` 在临时 NVMe 根上验证描述符传递、memfd、标准客户端动画、XKB 键盘、鼠标、关闭与重新连接。该专项回归也包含在 `make test-stage4` 中，日志和截图分别保存在 `build/stage4/test-wayland/` 与 `build/stage4/test/`。

默认使用 GOP 显示。`make run-stage4-gl` 启用 virtio-gpu/VirGL，桌面用它缩放背景图，窗口仍由 CPU 合成。`make test-stage4` 和 `make test-stage4-gl` 分别检查两条显示路径。

### Hyprland 实验镜像

`make stage4-hyprland-image` 生成单独的 768 MiB 根镜像，包含宿主的 Hyprland 及其动态库、Mesa 软件渲染器、键盘和字体资源。`make run-stage4-hyprland` 以快照模式启动该镜像，保留原有持久根和普通 Stage4 构建流程。

`make test-stage4-hyprland` 在临时 NVMe 根盘以普通用户运行 Hyprland 版本检测和 Lua 配置校验，检查 `flock`、`timerfd`、`signalfd` 和 `epoll`，并通过 Mesa surfaceless EGL 渲染和读回 RGBA 像素。日志保存在 `build/stage4/test-hyprland/`。

实验图形镜像使用 Hyprland 0.57.2 和 Aquamarine 0.16.0 的补丁。默认由 Hyprland 独立合成，Mesa 软件 EGL/GLES 将画面读回 XRGB8888 缓冲区，Aquamarine 经 `/dev/tty` 的 AkaOS ioctl 提交到 GOP 帧缓冲区并读取键鼠。无需外层 Wayland 服务、硬件渲染或 DRM/KMS。当前只支持一个固定分辨率的输出 `GOP-1`，宽和高各不超过 2048 像素。定时器按约 60 Hz 检查输入和待绘制的帧，不提供硬件垂直同步。

源码构建使用 CMake、Ninja 和支持 C++26 的编译器。先将 Aquamarine 0.16.0 和 hyprwayland-scanner 0.4.5 的源码归档交给 `tools/build_aquamarine_stage4.py`，安装到 `build/hypr-aquamarine/prefix`。然后用 `tools/build_hyprland_stage4.py` 指定该目录、Hyprland v0.57.2 的 Git 工作树（含该标签指定的 udis86 子模块）、Glaze v7.2.0、hyprland-protocols v0.8.0 和输出目录 `build/hypr-src/hyprland-build`。脚本核对版本并用本地源码构建。

`make test-stage4-aquamarine` 单独验证嵌套后端，使用两个共享内存缓冲区向 Stage4 桌面提交三帧并检查呈现回调。补丁版 Hyprland 编译完成后，用 `make stage4-hyprland-shm-image` 打包。运行 `make test-stage4-hyprland-direct` 验证直出，包括外层桌面和套接字均不存在、`hyprctl` 输出与屏幕分辨率一致、窗口像素、键鼠、退出与控制台再次接管。串口、截图及来宾日志在 `build/stage4/test-hyprland-direct/`。原嵌套回归为 `make test-stage4-hyprland-shm`。两个测试都检查封印后的 keymap FD 跨进程传递和 Unix socket 超时。

手动试用时，在宿主运行以下命令。它使用补丁版快照镜像，普通的 `make run` 和未打补丁的 `make run-stage4-hyprland` 不提供此启动方式。

```sh
make run-stage4-hyprland-shm
```

在来宾中以普通用户 `user` 登录，在前台运行以下命令。`hyprland-stage4` 是同一入口。

```sh
Hyprland
```

直出模式需要先退出正在运行的 `desktop`。要在窗口里运行，可改用 `Hyprland --nested`，启动器会复用或启动 `desktop`，通过 `wl_shm` 呈现到 `WAYLAND-1`。请保持命令在前台，以免 shell 抢走按键。默认 Lua 配置自动打开 `wayland-demo`，自定义配置可用 `Hyprland -c 文件路径` 指定。`Hyprland --version` 和 `Hyprland --verify-config` 不启动桌面。

把鼠标移入青绿色的演示窗口，按 `a` 应变紫，单击鼠标左键应变橙。默认配置下按 Esc 退出并返回 Shell。直出模式可单独按放左右 Super，默认的 Super+Return 打开另一个演示窗口，Super+M 退出。只有 `--nested` 仍由外层桌面从字符还原按键，仅覆盖可打印字符和部分控制键、转义序列，不能用来验证独立修饰键或快捷键。

启动器使用 `/tmp/h-<UID>`，要求运行目录归当前用户所有且权限为 `0700`。默认用户可用 `cat /tmp/h-1000/hyprland.log` 查看启动日志，同目录下的 `demo.log` 记录演示窗口，只有嵌套模式自动启动外层桌面时才写入 `desktop.log`。启动器打印实际的 NOFILE 限制。当前软硬上限仍为 256，本专项在该上限下通过。Wayland 键盘映射使用带封印的 memfd，不需要 `/dev/shm`。配置热重载仍受限于来宾缺少 inotify。

### 直出输入、显示与恢复

用 `O_RDWR | O_CLOEXEC` 打开 `/dev/tty`，调用 `AKA_WM_ACQUIRE` 后，同一个打开文件描述上的 `AKA_WM_INPUT` 每次返回一个 `aka_input_frame`。定义见 `include/aka_wm.h`。队列为空时默认阻塞，设置 `O_NONBLOCK` 后返回 `EAGAIN`，可用 `poll` 等待。内核与 Aquamarine 必须一起更新，直出不再提供旧的字符事件接口。

USB HID 和 PS/2 在 Set‑1 字符翻译前分流。帧带毫秒时间戳，按 Linux evdev 编号报告 `EV_KEY`（按下 1、释放 0、重复 2）、`EV_REL`（X、Y、滚轮）并以 `EV_SYN/SYN_REPORT` 结尾。当前只支持相对鼠标。队列容纳 256 帧，溢出时发送 `SYN_DROPPED` 并重放当前按住的键和按钮，丢失的位移无法恢复。Aquamarine 把按放交给 Hyprland 的标准键盘和 XKB 路径，忽略硬件重复，由 Wayland 客户端按重复配置处理。

独占期间，控制台不读键鼠、不翻译字符、不绘制光标或文本，原生桌面的显示调用返回 `EBUSY`。串口保留输出，输入丢弃。最后一个持有该打开文件描述的引用关闭时，内核清空队列并恢复文本控制台。跨会话仍按住的键必须先松开，避免把自动重复带回 Shell。

直出按紧密排列的 XRGB8888 读取源缓冲区，逐行按 GOP 实际 pitch 写入。1280×800 每次提交复制 4,096,000 字节。同步 ioctl 返回后 Aquamarine 才结束缓冲区访问并报告呈现。该时刻表示拷贝完成，无法保证显示器已经完成扫描。软件定时器没有垂直同步，快速运动仍可能撕裂，静态截图不能排除撕裂。

### 输入回归用例

1. `make test-input` 用模拟 i8042 检查 PS/2 和 USB 共享修饰键、溢出恢复、切换时按住的键和控制台字符。
2. `make test-stage4-hyprland-direct` 的 `raw-input.log` 应出现 `KEY_LEFTMETA`（125）和 `KEY_RIGHTMETA`（126）各自的 1、0，三键交叠、连续按键、长按重复值 2、相对位移和左键（272）按放。
3. 同一专项的 `demo.log` 检查单独按放两侧 Super、Super+A 按下时的 `super=1`、先松开 Super 再松开 A 时的 `super=0`，以及左键按放。正常退出、SIGKILL 和持有描述符的测试进程收到 SIGSEGV 后检查控制台重新接管。
4. `make test-stage4-hyprland-shm` 保留嵌套基线。两种模式均用 `wayland-demo`，可在 `build/stage4/test-hyprland-{direct,shm}/` 对照 `hyprland-window.ppm`、`hyprland-key.ppm`、`hyprland-pointer.ppm` 和 `demo.log`。

## i386 演示的启动和操作

在宿主机运行 `make runuefi`，进入系统后输入
`compositor`。合成器启动两个独立的 `/usr/bin/wayland_client` 进程。Spectrum 按帧
回调更新柱状图，Horizon 提交一张静态风景图。两者都在各自的共享内存中绘图。

- Tab 切换前景窗口，方向键每次移动 16 像素。
- 用鼠标左键单击窗口可将它置顶，按住标题栏可以拖动。
- 按 Q 关闭演示，回到启动它的 Shell。

宿主机也可以运行 `make run-wayland`，或用
`make efi CMDLINE='init=/usr/bin/compositor'` 生成直接进入演示的镜像。
此时合成器是第一个用户进程，退出会进入内核 Shell。

`compositor --server` 只监听连接，供自行启动客户端的程序使用。套接字名为
`/tmp/wayland-compositor-0`，属于内核的本地名称表，不会创建磁盘文件。
单独运行 `wayland_client` 需要已经启动的合成器。当前 Shell 和合成器共享
键盘输入队列，交互演示建议使用前台的 `compositor`。

## i386 演示的支持范围

这是给本系统原生程序使用的 Wayland 协议子集。当前接受两个并发连接，
每个连接有独立的对象 ID 空间，支持一个注册表、一个顶层窗口、最多 4 个共享内存池、
8 个缓冲区和一个未完成的帧回调。每个窗口的内容最多 352 × 224 像素。
显示模式要求宽度在 480 到 4096 像素之间，高度至少 360 像素。

| 接口 | 当前行为 |
| --- | --- |
| `wl_display`、`wl_registry` | 通过 get_registry 和 sync 发现全局对象，按名称、接口和版本绑定，支持 delete_id |
| `wl_compositor`、`wl_surface` | 创建和销毁表面，支持零偏移 attach、damage、frame、commit 和空缓冲区取消映射 |
| `wl_shm`、`wl_shm_pool`、`wl_buffer` | 支持 XRGB8888 和预乘 alpha 的 ARGB8888，检查偏移、步幅和范围，复制完成后发送 release |
| `xdg_wm_base`、`xdg_surface`、`xdg_toplevel` | 创建顶层窗口、设置标题、初始空提交、configure / ack_configure 和关闭事件 |

三个全局接口均通告版本 1，仅实现表中列出的功能。首个带内容的提交需要先
确认窗口配置。合成器每次复制整个新缓冲区，保留快照供遮挡恢复和移动使用。
帧回调在绘制之后送达，使用 PIT 单调时钟，目标上限为每秒 20 帧。
键鼠事件由合成器处理。尚无 `wl_seat` 输入转发、弹出窗口、GPU 加速或
完整的桌面工具包兼容性。当前只在 QEMU 中验证。

## 传输和资源管理

- `user/wayland_wire.h` 定义本机字节序的消息头、对齐字符串和流式读取。
  单条消息上限 4096 字节。短读保留至下次处理，无法及时接收完整写入的对端会断开。
- `src/kernel/local_socket.c` 支持非阻塞 `AF_UNIX/SOCK_STREAM`。
  两个方向分别有 4 KiB 字节队列。暂时无数据或空间时返回 `-EAGAIN`。
  描述符通过本系统的 `sys_send_fd` 和 `sys_recv_fd` 按顺序传递，每方向最多
  8 个。发送端先排入共享文件描述符，再发送 `wl_shm.create_pool` 字节。
  未实现通用的 `sendmsg/recvmsg` 和 `SCM_RIGHTS`，现成的 Linux
  Wayland 客户端需要移植传输层。
- `src/kernel/shared_file.c` 提供 `sys_memfd_create(size)` 和有限的
  `mmap/munmap`。文件大小固定，上限 1 MiB。映射使用空地址提示、
  `MAP_SHARED`、页对齐偏移和只读或读写权限。地址空间、打开的文件和
  待接收的描述符分别持有引用，fork 保留共享映射，最后一个引用释放时回收物理页。
- `user/wayland_server.h` 处理请求，`user/compositor.c` 管理窗口和绘制。
  合成器分条调用 `sys_wm_blit`，由内核处理 GOP 行距和颜色通道顺序。

## 回归测试

运行 `make test-wayland`。测试通过 QEMU 从 EFI USB 镜像启动，先执行
`wltest` 检查套接字、描述符传递、共享映射、fork、回收、拆包和错误请求，
再检查两次图形会话的实际像素、动画、焦点、移动、USB 鼠标拖动和退出。
截图与日志保存在 `build/wayland/`。复用同一镜像还可以运行以下配置。

```sh
python3 tools/test_uefi_boot.py --wayland --ps2 --memory 256 --output-dir build/wayland
python3 tools/test_uefi_boot.py --wayland --memory 4608 --output-dir build/wayland
```
