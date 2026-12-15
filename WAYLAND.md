# AkaOS 的 Wayland 桌面和演示

## 第四阶段 x86-64 桌面

运行 `make run`，登录后输入 `desktop`。程序坞可以打开或恢复终端、文件浏览器和笔记窗口。Tab 切换窗口，Esc 返回 Shell。终端逐条执行 Shell 命令，文件浏览器支持目录导航和文本预览，笔记按回车保存到 `notes.txt`。

`user/desktop64.c` 使用 Wayland 协议子集，支持三个内置客户端，提供 `wl_shm`、xdg 顶层窗口和 `wl_seat` 键鼠输入。每个客户端只有一个顶层窗口，内容区最大为 352 × 224 像素。当前使用原生文件描述符传递接口，尚不能直接运行通用 Linux Wayland 客户端。

默认使用 GOP 显示。`make run-stage4-gl` 启用 virtio-gpu/VirGL，桌面用它缩放背景图，窗口仍由 CPU 合成。`make test-stage4` 和 `make test-stage4-gl` 分别检查两条显示路径。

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
每个连接有独立的对象 ID 空间，支持一个注册表、一个顶层窗口、一个共享内存池、
一个缓冲区和一个未完成的帧回调。每个窗口的内容最多 352 × 224 像素。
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
