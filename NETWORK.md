# AkaOS 的 IPv4 网络

## 启动和使用

默认的第四阶段入口 `make run` 和 `make runreal` 使用 RTL8139 网卡与 DHCP，登录后可用 `net` 查看网络状态，用 `net ping 10.0.2.2` 检查虚拟网关。

`make test-stage4` 分别用 RTL8139 和 E1000 检查地址分配与网关连通性。`wifi` 和 `wlan` 通过 COM2 控制外接 ESP-AT 模块，由模块完成无线连接、DHCP 和 TCP。回归使用模拟的串口对端检查加入网络、查询、HTTP 请求和断开流程，尚未验证实体无线模块或支持常见 PCIe、USB 无线网卡。

当前可用的 WLAN 设备是带 ESP-AT 固件的串口模块，连接到 COM2（115200 8N1，内核设备为 `/dev/ttyS1`）。登录 root 后可以运行：

```sh
wlan scan
wlan join SSID
wlan status
wlan get example.com
wlan leave
```

`join` 会在终端中读取 WPA 密码，模块负责关联、DHCP 和 TCP。`wlan` 是 `wifi` 的同一程序别名。机内的 Qualcomm Atheros QCA9565（168c:0036）目前只会被 PCI 枚举，尚未接入 ath9k 级别的 802.11 驱动、校准数据、WPA 握手或内核 IPv4 网卡路径，因此不能直接使用该内置无线芯片。

本章后续描述 i386 网络实现。`make runuefi` 默认提供本机回环，`make run-net` 启用 QEMU E1000 和 DHCP。如需指定其他初始程序，使用 `make runuefi CMDLINE='init=/bin/sh net=dhcp'`，将其中的 `/bin/sh` 换成目标路径。

在用户 shell 中运行以下命令。前两条不需要外部服务，第三条检查 QEMU 的虚拟网关。

```sh
net
net ping 127.0.0.1
net ping 10.0.2.2
```

`net` 读取 `/proc/net`，每次打开时生成快照。可根据 eth0 状态定位问题。

| 状态 | 含义 |
|---|---|
| disabled | 没有传入 `net=dhcp`，内核未接管网卡 |
| unavailable | 没有匹配的 PCI 设备，或 BAR 映射、复位、读取 MAC 失败 |
| e1000 link down | 网卡已初始化，链路尚未接通 |
| e1000 DHCP pending | 正在获取租约，未配置外部 IPv4 地址 |
| e1000 up | 地址可用，查看 IPv4、Mask、Gateway 和 DNS 字段 |

在本仓库的 QEMU 用户网络测试中，客户机取得 `10.0.2.15/24`，网关为
`10.0.2.2`，DNS 为 `10.0.2.3`。这些地址由 DHCP 提供。可用 `QEMU_NIC`
覆盖默认的 `-nic user,model=e1000,ipv6=off`。网卡初始化失败或 DHCP 未回应都不会阻止启动。

`net dns NAME [SERVER [PORT]]` 发起一次 UDP A 记录查询，可指定测试服务器和端口。
`net http HOST [PORT]` 使用明文 HTTP/1.0 请求根路径并显示响应，默认端口 80。
例如在宿主的回环地址 8080 端口已有 HTTP 测试服务时，可运行 `net http 10.0.2.2 8080`。
这些工具的收发超时为 5 秒。DNS 只处理 512 字节以内、在同一回答中能解析完的 A 和 CNAME 记录。

## 分层与资源

| 层 | 实现和职责 |
|---|---|
| 网卡 | `arch/e1000.c` 接管一块 PCI 82540EM（8086:100e），通过 32 位 BAR0 访问寄存器。32 个接收描述符和 16 个发送描述符各配 2048 字节缓冲区。 |
| IPv4 | `net/ipv4.c` 处理以太网、8 项 ARP 缓存、直连子网、默认网关、回环、校验和、UDP 和 ICMP 回显。MTU 为 1500，UDP 数据最多 1472 字节。 |
| 配置 | `net/dhcp.c` 处理发现、请求、续租、重新绑定和失效。断线撤销地址，恢复链路后重新申请。 |
| 传输 | `net/socket.c` 和 `net/tcp.c` 共用 16 个端点，包含监听、等待 accept 和正在关闭的连接。每个 UDP 或 ICMP 端点可排队 4 个报文。 |
| 系统调用 | `src/kernel/inet.c` 校验用户地址，转换字节序，对接原生和 Linux i386 ABI。文件描述符沿用现有 dup、fork 和最后一次 close 语义。 |
| 用户态 | `user/net.c` 提供状态、ping、DNS 和 HTTP 命令。现有 Wayland 继续使用独立的 AF_UNIX 实现。 |

单 CPU 上，系统调用和 PIT 中断在关中断状态下操作协议栈。每 10 ms 最多处理 8 个网卡描述符和
8 个回环报文。收包回调返回前复制需要保留的数据，发送时复制到 DMA 缓冲区或回环队列。
包缓冲区和端点池位于内核静态内存，网卡只访问低地址恒等映射的内核缓冲区。
阻塞调用在操作之间用 `sti; hlt; cli` 等待下一次中断，允许定时器调度其他任务。

TCP 支持主动连接、被动监听、半关闭、确认和超时重传。每个连接的接收缓冲区为 4096 字节，
最多保留一个未确认段，应用需处理短读和短写。乱序数据通过重复 ACK 请求重传。
关闭文件后，未完成的发送和 FIN 最多继续保留 15 秒。RX、TX 统计网卡帧数，
Drops 统计 IP/传输层校验失败和数据报队列溢出，TCPRetries 包含等待 ARP 时的重试。

## 应用接口与限制

原生 C 程序包含 `<netinet/in.h>` 和 `<unistd.h>`。使用 `struct sockaddr_in`、
`htons` 和 `htonl`，创建 `AF_INET` 的 `SOCK_STREAM` 或 `SOCK_DGRAM`。
ICMP 仅支持 `SOCK_DGRAM + IPPROTO_ICMP` 回显，内核设置标识符和校验和。

- 提供 `bind/connect/listen/accept`、`getsockname/getpeername`、`send/recv`、
  `sendto/recvfrom`、`read/write`、TCP `shutdown` 和 `close`。
- 可通过 `SOCK_NONBLOCK` 或 `MSG_DONTWAIT` 避免等待。支持 `SOCK_CLOEXEC`、
  `MSG_PEEK`、数据报 `MSG_TRUNC`、`SO_ERROR` 和 32 位 timeval 的收发超时。
- Linux i386 支持旧式 `socketcall` 和对应独立系统调用，包括 `accept4`。
  原生接口直接返回负错误码。Linux glibc 将其转换为 -1 和 errno。

目前只验证了 QEMU 模拟网卡。实体网卡、Wi-Fi、IPv6、IP 分片重组、TLS、
完整 TCP 拥塞控制和 TIME_WAIT、套接字的 poll/select、sendmsg/recvmsg 以及
Linux libc 的域名解析均不在首版验证范围内。初始序号和事务 ID 可预测，
建议仅在受控测试网络中运行。

## 回归

`make test-net-stack` 用 ASan/UBSan 运行主机协议测试，无需联网。测试覆盖租约、
路由、校验和、重传超时、断线和队列上限。

`make test-net` 还会编译一个 Linux i386 静态测试程序，需要宿主具有 32 位 glibc 静态库。
它生成独立的 `build/network/disk.img`，在 256 MiB 的 q35 上测试 E1000、回环、
虚拟网关、DNS、HTTP、Linux 套接字和断线恢复。DNS 和 HTTP 测试服务只绑定宿主
`127.0.0.1` 的临时端口，无需访问公网。该目标不修改 `a.img`。

可在构建后复用镜像验证两档内存。

```sh
python3 tools/test_uefi_boot.py --network --image build/network/disk.img --memory 256 4608 --output-dir build/network
```
