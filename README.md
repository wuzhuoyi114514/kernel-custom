# AkaOS

AkaOS 是一个实验性操作系统，当前主线是原生 x86-64 内核和第四阶段用户环境。系统从 UEFI 启动，由 `/sbin/init` 管理服务和本地登录。项目也保留了 i386 内核和回归测试。

## 在 QEMU 中运行

在 x86-64 Linux 上构建。需要 GNU Make、GCC、binutils、NASM、Clang、LLD、glibc 和 libcrypt 开发文件，以及系统 Python 3、e2fsprogs、dosfstools、mtools、sgdisk、sfdisk 和 QEMU。第四阶段还需要 pkg-config、libdrm 开发头文件、[Wayland 构建依赖](WAYLAND.md#第四阶段-x86-64-桌面) 和宿主机的 Bash、Coreutils、Python、GCC、sqlite3、curl、git 等程序，具体路径见[系统说明](SYSTEM.md)。镜像构建器通过 `debugfs` 在 ext2 镜像内设置属主和特权位，普通用户即可构建。仓库提供 QEMU 使用的 OVMF 固件。

```sh
make -j4
make run
```

首次启动时分别为 `root` 和 `user` 设置密码。用 `user` 登录，输入 `desktop` 打开桌面，按 Esc 返回 Shell。用 `exit` 退出登录，切换到 `root` 后可用 `poweroff` 关机。

| 命令 | 用途 |
| --- | --- |
| `make run` | QEMU 使用 NVMe 持久根盘 |
| `make runreal` | QEMU 使用 USB 启动盘、USB 持久根盘和 USB 键鼠，关闭 PS/2 |
| `make stage4-usb-image` | 生成 `build/stage4/akaos-stage4-usb.img`，写盘前请阅读 [UEFI 说明](UEFI.md) |
| `make test-stage4` | 在临时磁盘上验证启动、持久化、权限、驱动、包管理和桌面 |
| `make test-stage4-drm` | 用 QEMU 验证[用户态 DRM 运行时](SYSTEM.md#用户态-drm-运行时)、PCI 映射、MSI 和屏幕像素 |
| `make test-uefi` | 验证 i386 兼容系统的 UEFI 启动 |

`make run` 和 `make runreal` 默认共用一个本地持久盘，可用 `S4_ROOT` 指定其他路径。磁盘镜像、备份、日志和构建产物均留在本地。从早期版本升级时，请先备份旧仓库中受 Git 跟踪的 `a.img`、`b.img` 等磁盘。

用 `make run CMDLINE='quiet'` 隐藏屏幕上的内核启动日志，或用 `make runreal CMDLINE='init=/bin/sh'` 直接进入维护 Shell。进入系统后可用 `cat /proc/cmdline` 查看[内核启动参数](SYSTEM.md#内核启动参数)。

## 项目文档

[开发进度](goal.md) · [系统与兼容性](SYSTEM.md) · [USB](USB.md) · [网络](NETWORK.md) · [Wayland 桌面](WAYLAND.md)
