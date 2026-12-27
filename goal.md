# AkaOS 开发目标

当前主线是第四阶段的原生 x86-64 系统。默认用 `make` 构建，`make run` 使用 NVMe 持久根盘，`make runreal` 使用 USB 根盘和 USB 键鼠。主回归 `make test-stage4` 使用临时磁盘。实机写盘前请阅读[单 U 盘启动说明](UEFI.md#第四阶段单-u-盘启动)，`make runusb` 会覆盖目标整盘。

## 第四阶段 · 近期目标

按优先级排列。勾选只表示列出的验收范围已经通过，QEMU 测试与实机验证分开记录。

- [x] **普通用户构建镜像**。去掉 Stage4 对 `fakeroot` 和宿主 `chown` 的依赖。在只映射当前 UID/GID 的环境中运行 `make stage4-image`，检查 ext2 一致性、私有主目录、临时目录、`sudoers` 和 setuid 程序权限。
- [x] **账户与权限**。`useradd`、`userdel`、`passwd`、`su`、`sudo` 和 `groups` 共用 `/etc/passwd`、`shadow` 和 `group`，内核区分 saved ID，支持附加组、set-ID 执行和 `AT_SECURE`。`make test-stage4` 在 NVMe 和 USB 临时根上验证账户操作、授权拒绝、身份切换、附加组隔离和重启后登录。
- [x] **用户态 DRM**。`drm-run` 通过 PCI BAR 租约导出标准 VGA 和 QEMU EDU，支持 memfd 帧缓冲、EDU MSI/eventfd 和降权。`make test-stage4-drm` 验证权限、中断处理、崩溃回收和屏幕像素。
- [x] **PTY 与 Hyprland 实验桌面**。PTY 通过 `pty-abi` 回归；Hyprland 0.57.2 与 Aquamarine 0.16.0 以直出和嵌套模式运行 `wayland-demo`。`make test-stage4-hyprland-direct` 和 `make test-stage4-hyprland-shm` 验证窗口像素、键鼠和控制台接管，`make test-stage4-aquamarine` 验证嵌套后端的共享内存呈现。
- [ ] **Hyprland 终端**。让 Kitty 在直出 Hyprland 中打开窗口并执行命令；`make test-stage4-kitty` 已验证 `kitty --version` 和 PTY，但仍停在等待窗口。
- [ ] **SQLite 持久化**。普通用户在主目录建库，分别提交和回滚事务。重启后检查只保留已提交数据，且 `PRAGMA integrity_check` 返回 `ok`。
- [ ] **本地 HTTP 通信**。用客户机的 Python 启动回环 HTTP 服务，用 `curl` 读取已知文件，核对响应内容，验证服务退出后端口可复用。
- [ ] **Git 本地工作流**。在客户机初始化仓库、暂存、提交并修改文件，重启后用 `git status` 和 `git diff` 验证状态。镜像已包含 Git、SQLite 和 curl，应用验收独立于系统调用测试。
- [ ] **内置无线网卡**。首个目标是 QCA9565（PCI `168c:0036`）的设备识别、初始化和实机扫描。随后验证关联、WPA2、DHCP 和网关连通性。现有 ESP-AT 串口测试只覆盖外接模块协议。

## 第四阶段 · 已有能力与后续工作

| 方向 | 已有能力 | 后续验收 |
| --- | --- | --- |
| 启动与存储 | UEFI、NVMe 和 xHCI USB 持久根盘、单盘启动、保留用户数据的升级 | 在实机检查根挂载、重启持久化与断电恢复 |
| 服务与账户 | PID 1 监管和重载服务；`useradd`/`userdel`/`passwd`/`su`/`sudo`/`groups`，saved ID、附加组和 `AT_SECURE` | 多控制台登录，验证会话间输入与后台任务隔离 |
| [网络](NETWORK.md) | E1000、RTL8139 的 DHCP 和 ping，`wifi` / `wlan` 通过 COM2 控制 ESP-AT | 接入内置网卡，验证普通套接字能经无线链路收发 |
| Linux 兼容 | 文件共享映射、区间锁、PTY、signalfd/timerfd、eventfd、`PR_SET_NO_NEW_PRIVS`、UDP 和 Unix 套接字描述符传递已有 ABI 测试 | 把上面的应用工作流纳入系统回归 |
| 软件包 | `pkg` 支持本地单个 ELF 的打包、安装、升级、列出、校验和卸载 | 校验损坏包、卸载残留和升级失败后的恢复，再扩展依赖管理和在线仓库 |
| [Wayland 与桌面](WAYLAND.md) | 终端、文件浏览和笔记，支持 Linux libwayland 客户端、共享内存、帧回调、键鼠与窗口关闭重连；Hyprland 0.57.2 直出和嵌套实验镜像 | 修复 Kitty 终端窗口，增加应用启动器、系统设置、剪贴板和窗口缩放 |
| 用户态 DRM | `drm-run` 标准 VGA 驱动、PCI BAR 租约、EDU MSI/eventfd 与降权 | 通用 GEM/PRIME、IOMMU 与 DMA 隔离，再扩展 GPU 渲染 |
| 图形与声音 | GOP 桌面、可选 VirGL 壁纸缩放，AC’97 支持 48 kHz 双声道播放 | 验证 GPU 窗口合成和 CPU 回退，补充 HD Audio 与录音 |

[第四阶段回归范围](SYSTEM.md#第四阶段的验证范围) · [构建和启动](README.md#在-qemu-中运行)

## 已完成的早期阶段

保留独立构建和兼容性回归入口。以下勾选表示已有基础实现，具体限制见各阶段的系统说明。

### 第一阶段：完善基础使用体验

- [x] 硬盘持久化存储，重启保留文件
- [x] 完善文件删除、重命名、复制和移动
- [x] 实现 cp、mv、rm、touch、grep、find
- [x] 实现文本编辑器
- [x] 尝试运行 BusyBox
- [x] 完善系统配置文件

### 第二阶段：升级内核

- [x] 原生 x86-64 内核启动与用户态执行
- [x] 突破 128 MiB 内存限制
- [x] 动态内核内存管理
- [x] 按需分页
- [x] 写时复制 COW
- [x] 多线程
- [x] SMP 多核支持
- [x] 完善进程调度器

[启动方式、验证方法和限制](SYSTEM.md#第二阶段的原生-x86_64-系统)

### 第三阶段：提高 Linux 兼容性

- [x] Linux ELF64 加载
- [x] 扩展 Linux 系统调用
- [x] 完善信号处理
- [x] 支持 pthread、futex
- [x] 支持 poll、select、epoll
- [x] 运行 Bash、GNU Coreutils
- [x] 运行 Python、GCC

[第三阶段的启动、验证和兼容范围](SYSTEM.md#第三阶段的-linux-x86_64-兼容层)
