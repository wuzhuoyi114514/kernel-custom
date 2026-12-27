#define _GNU_SOURCE
#include "../stage4/drm/linux.h"
#include "../stage4/drm/protocol.h"
#include "../stage4/userdb.h"
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/sysinfo.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "drm ABI FAIL line %d: %s errno=%d\n", \
    __LINE__, #expr, errno); return 1; } } while (0)

static volatile uint32_t *regs;
static int acknowledge(int irq, void *data) {
    (void)irq;
    struct pci_dev *dev = data;
    unsigned status = readl(regs + 0x24 / 4);
    if (ioctl(dev->fd, AKA_PCI_EDU_ACK, status)) return -errno;
    return status;
}

static int check_ids(void) {
    uid_t r, e, s;
    gid_t gr, ge, gs;
    CHECK(!getresuid(&r, &e, &s) && r == 1000 && e == r && s == r);
    CHECK(!getresgid(&gr, &ge, &gs) && gr == 1000 && ge == gr && gs == gr);
    CHECK(setuid(0) == -1 && errno == EPERM);
    CHECK(setgid(0) == -1 && errno == EPERM);
    CHECK(prctl(PR_GET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) == 1);
    CHECK(prctl(PR_SET_NO_NEW_PRIVS, 0L, 0L, 0L, 0L) == -1 && errno == EINVAL);
    CHECK(open(AKA_PCI_NODE, O_RDWR) == -1 && errno == EACCES);
    return 0;
}

static int owner(int event, int sig) {
    struct pci_dev vga, edu;
    CHECK(!pci_get_device(&vga, 0x1234, 0x1111));
    CHECK(!pci_get_device(&edu, 0x1234, 0x11e8));
    volatile uint32_t *fb = pci_iomap(&vga, 0, 4096);
    regs = pci_iomap(&edu, 0, 4096);
    CHECK(fb && regs);
    int pair[2];
    struct drm_message msg = {0};
    CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
    CHECK(drm_send(pair[0], &msg, vga.fd) == -1 && errno == EOPNOTSUPP);
    CHECK(!close(pair[0]) && !close(pair[1]));
    int child = fork(), status;
    CHECK(child >= 0);
    if (!child) _exit(fcntl(vga.fd, F_GETFD) == -1 && errno == EBADF &&
                      mprotect((void *)fb, 4096, PROT_READ) == -1 && errno == ENOMEM ? 0 : 1);
    CHECK(waitpid(child, &status, 0) == child && !status);
    CHECK(!ioctl(edu.fd, AKA_PCI_IRQ, event));
    CHECK(!ioctl(edu.fd, AKA_PCI_EDU_RAISE, 3));
    struct pollfd p = {.fd = event, .events = POLLIN};
    CHECK(poll(&p, 1, 1500) == 1 && p.revents == POLLIN);
    struct udb_user user;
    CHECK(udb_user("user", &user) && !udb_become(&user));
    CHECK(!prctl(PR_SET_NO_NEW_PRIVS, 1L, 0L, 0L, 0L) && !check_ids());
    CHECK(ioctl(vga.fd, AKA_PCI_ENUM, &vga.info) == -1 && errno == EACCES);
    CHECK(ioctl(vga.fd, AKA_PCI_CLAIM, edu.info.index) == -1 && errno == EACCES);
    CHECK(ioctl(edu.fd, AKA_PCI_IRQ, -1) == -1 && errno == EACCES);
    CHECK(ioctl(edu.fd, AKA_PCI_EDU_RAISE, 4) == -1 && errno == EACCES);
    CHECK(ioctl(vga.fd, AKA_PCI_EDU_ACK, 1) == -1 && errno == EACCES);
    CHECK(!pci_iomap(&vga, 0, 4096) && errno == EACCES);
    CHECK(!pci_iomap(&vga, 2, 4096) && errno == EACCES);
    uint32_t old = readl(fb);
    writel(old ^ 0xffffff, fb);
    CHECK(readl(fb) == (old ^ 0xffffff));
    writel(old, fb);
    uint64_t count;
    CHECK(!eventfd_read(event, &count) && count == 1 && readl(regs + 0x24 / 4) == 3);
    CHECK(!ioctl(edu.fd, AKA_PCI_EDU_ACK, 1) && readl(regs + 0x24 / 4) == 2);
    /* Leave the second cause pending and both leases live. */
    if (sig == SIGSEGV) writel(0, regs + 0x24 / 4);
    else kill(getpid(), SIGKILL);
    return 1;
}

static int recover_owner(int sig) {
    int event = eventfd(0, EFD_NONBLOCK), status;
    CHECK(event >= 0);
    int pid = fork();
    CHECK(pid >= 0);
    if (!pid) _exit(owner(event, sig));
    CHECK(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == sig);
    uint64_t count;
    CHECK(!eventfd_read(event, &count) && count == 1);
    struct pci_dev dev;
    CHECK(!pci_get_device(&dev, 0x1234, 0x1111) && !close(dev.fd));
    CHECK(!pci_get_device(&dev, 0x1234, 0x11e8));
    regs = pci_iomap(&dev, 0, 4096);
    CHECK(regs && !readl(regs + 0x24 / 4));
    struct irq irq;
    CHECK(!request_irq(&dev, &irq, acknowledge, &dev));
    CHECK(!ioctl(dev.fd, AKA_PCI_EDU_RAISE, 4) && dispatch_irq(&irq, 1500) == 4);
    CHECK(eventfd_read(event, &count) == -1 && errno == EAGAIN);
    free_irq(&dev, &irq);
    CHECK(!close(event) && !munmap((void *)regs, 4096) && !close(dev.fd));
    return 0;
}

/* A successful exec must release the device even with CLOEXEC cleared and
 * an active MSI route. The new program must be able to claim it again. */
static int exec_owner(void) {
    struct pci_dev edu;
    struct irq irq;
    CHECK(!pci_get_device(&edu, 0x1234, 0x11e8));
    CHECK(pci_iomap(&edu, 0, 4096));
    CHECK(!request_irq(&edu, &irq, acknowledge, &edu));
    CHECK(!fcntl(edu.fd, F_SETFD, 0) && fcntl(edu.fd, F_GETFD) == 0);
    char fd[24];
    snprintf(fd, sizeof(fd), "%d", edu.fd);
    execl("/usr/bin/drm-abi", "drm-abi", "after-exec", fd, (char *)NULL);
    return 1;
}

static int irq_stress(struct pci_dev *dev) {
    int bad = eventfd(0, EFD_SEMAPHORE);
    CHECK(bad >= 0 && ioctl(dev->fd, AKA_PCI_IRQ, bad) == -1 && errno == EINVAL);
    CHECK(!close(bad));
    bad = eventfd(1, 0);
    CHECK(bad >= 0 && ioctl(dev->fd, AKA_PCI_IRQ, bad) == -1 && errno == EINVAL);
    CHECK(!close(bad));
    struct irq irq;
    CHECK(!request_irq(dev, &irq, acknowledge, dev));
    CHECK(ioctl(dev->fd, AKA_PCI_IRQ, irq.fd) == -1 && errno == EBUSY);
    CHECK(!ioctl(dev->fd, AKA_PCI_EDU_RAISE, 1));
    struct pollfd p = {.fd = irq.fd, .events = POLLIN};
    CHECK(poll(&p, 1, 1500) == 1 && p.revents == POLLIN);
    for (int i = 0; i < 4096; i++)
        CHECK(!ioctl(dev->fd, AKA_PCI_EDU_RAISE, 1u << (i % 4)));
    uint64_t count;
    CHECK(!eventfd_read(irq.fd, &count) && count == 1 && readl(regs + 0x24 / 4) == 15);
    CHECK(ioctl(dev->fd, AKA_PCI_EDU_ACK, 16) == -1 && errno == EINVAL);
    CHECK(eventfd_read(irq.fd, &count) == -1 && errno == EAGAIN);
    CHECK(!ioctl(dev->fd, AKA_PCI_EDU_ACK, 1));
    CHECK(dispatch_irq(&irq, 1500) == 14 && !readl(regs + 0x24 / 4));
    CHECK(dispatch_irq(&irq, 0) == -ETIMEDOUT);
    /* Force saturation before a real delivery. ACK succeeds only after the ISR. */
    CHECK(!eventfd_write(irq.fd, UINT64_MAX - 1));
    CHECK(!ioctl(dev->fd, AKA_PCI_EDU_RAISE, 2));
    for (int i = 0; ioctl(dev->fd, AKA_PCI_EDU_ACK, 2); i++) {
        CHECK(errno == EINVAL && i < 100);
        usleep(10000);
    }
    CHECK(!eventfd_read(irq.fd, &count) && count == UINT64_MAX - 1);
    CHECK(!ioctl(dev->fd, AKA_PCI_EDU_RAISE, 8) && dispatch_irq(&irq, 1500) == 8);
    free_irq(dev, &irq);
    return 0;
}

/* As drm-run's client, keep both sides of a real dumb buffer live until the
 * supervisor kills the server. Its stdout is our synchronization pipe. */
static int client(int sock) {
    CHECK(!check_ids());
    struct drm_message msg = {.cmd = DRM_IOCTL_MODE_ATOMIC};
    CHECK(!drm_send(sock, &msg, -1) && drm_receive(sock, &msg, NULL) == 1 && msg.status == -ENOTTY);
    msg = (struct drm_message){.cmd = AKA_DRM_MODE};
    CHECK(!drm_send(sock, &msg, -1) && drm_receive(sock, &msg, NULL) == 1 && !msg.status);
    unsigned w = msg.mode.width, h = msg.mode.height;
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_CREATE_DUMB,
                               .create = {.width = w, .height = h, .bpp = 32}};
    CHECK(!drm_send(sock, &msg, -1) && drm_receive(sock, &msg, NULL) == 1 && !msg.status);
    size_t size = msg.create.size;
    CHECK(size == (size_t)w * h * 4 && size > 1024 * 1024);
    msg = (struct drm_message){.cmd = DRM_IOCTL_MODE_MAP_DUMB, .map.handle = msg.create.handle};
    int fd;
    CHECK(!drm_send(sock, &msg, -1) && drm_receive(sock, &msg, &fd) == 1 && !msg.status && fd >= 0);
    volatile char *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(pixels != MAP_FAILED);
    for (size_t i = 0; i < size; i += 4096) pixels[i] = 42;
    CHECK(write(1, "R", 1) == 1);
    CHECK(drm_receive(sock, &msg, NULL) == 0 && pixels[0] == 42);
    CHECK(!munmap((void *)pixels, size) && !close(fd));
    CHECK(write(1, "D", 1) == 1);
    return 0;
}

static int restart_runtime(void) {
    struct sysinfo before, after;
    CHECK(!sysinfo(&before));
    for (int i = 0; i < 3; i++) {
        int pipefd[2], status;
        CHECK(!pipe(pipefd));
        int pid = fork();
        CHECK(pid >= 0);
        if (!pid) {
            if (dup2(pipefd[1], 1) != 1) _exit(1);
            execl("/usr/bin/drm-run", "drm-run", "user", "/usr/bin/drm-abi", (char *)NULL);
            _exit(1);
        }
        char marker;
        CHECK(!close(pipefd[1]) && read(pipefd[0], &marker, 1) == 1 && marker == 'R');
        struct pci_dev vga;
        CHECK(pci_get_device(&vga, 0x1234, 0x1111) == -EBUSY);
        CHECK(!kill(pid, SIGKILL) && waitpid(pid, &status, 0) == pid);
        CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
        CHECK(read(pipefd[0], &marker, 1) == 1 && marker == 'D');
        CHECK(!read(pipefd[0], &marker, 1) && !close(pipefd[0]));
        CHECK(!pci_get_device(&vga, 0x1234, 0x1111) && !close(vga.fd));
    }
    CHECK(!sysinfo(&after) && after.freeram + 1024 * 1024 >= before.freeram);
    return 0;
}

int main(int argc, char **argv) {
    const char *sock = getenv("AKA_DRM_FD");
    if (sock) return client(atoi(sock));
    struct pci_dev dev, other;
    if (argc == 3 && !strcmp(argv[1], "after-exec")) {
        CHECK(fcntl(atoi(argv[2]), F_GETFD) == -1 && errno == EBADF);
        CHECK(!pci_get_device(&dev, 0x1234, 0x11e8));
        struct irq irq;
        CHECK(!request_irq(&dev, &irq, acknowledge, &dev));
        free_irq(&dev, &irq);
        CHECK(!close(dev.fd));
        return 0;
    }
    if (getuid()) {
        CHECK(pci_get_device(&dev, 0x1234, 0x1111) == -EACCES);
        puts("drm ABI denied unprivileged PCI");
        return 0;
    }
    CHECK(!pci_get_device(&dev, 0x1234, 0x1111));
    CHECK(ioctl(dev.fd, AKA_PCI_IRQ, 0) < 0 && errno == EOPNOTSUPP);
    CHECK(mmap(NULL, 4096, PROT_WRITE, MAP_SHARED, dev.fd, AKA_PCI_OFFSET(2)) == MAP_FAILED &&
          errno == EACCES);
    CHECK(mmap(NULL, 8192, PROT_READ, MAP_SHARED, dev.fd, AKA_PCI_OFFSET(2)) == MAP_FAILED &&
          errno == EINVAL);
    CHECK(mmap(NULL, 4096, PROT_READ, MAP_SHARED, dev.fd, 4096) == MAP_FAILED && errno == EINVAL);
    CHECK(mmap(NULL, 4096, PROT_EXEC, MAP_SHARED, dev.fd, 0) == MAP_FAILED && errno == EACCES);
    CHECK(mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, dev.fd, 0) == MAP_FAILED && errno == EACCES);
    void *mem = pci_iomap(&dev, 0, 12288);
    CHECK(mem && !close(dev.fd));
    int zero = open("/dev/zero", O_RDONLY);
    CHECK(zero >= 0 && read(zero, mem, 1) == -1 && errno == EFAULT);
    CHECK(!close(zero));
    CHECK(mprotect(mem, 4096, PROT_EXEC) < 0 && errno == EACCES);
    CHECK(madvise(mem, 4096, MADV_DONTNEED) < 0 && errno == EINVAL);
    CHECK(!munmap((char *)mem + 4096, 4096));
    CHECK(pci_get_device(&other, 0x1234, 0x1111) == -EBUSY);
    int child = fork(), status;
    CHECK(child >= 0);
    if (!child) _exit(mprotect(mem, 4096, PROT_READ) == -1 && errno == ENOMEM ? 0 : 1);
    CHECK(waitpid(child, &status, 0) == child && !status);
    CHECK(!munmap(mem, 4096));
    CHECK(pci_get_device(&other, 0x1234, 0x1111) == -EBUSY);
    CHECK(!munmap((char *)mem + 8192, 4096));
    CHECK(!pci_get_device(&other, 0x1234, 0x1111) && !close(other.fd));
    CHECK(!pci_get_device(&dev, 0x1234, 0x11e8));
    regs = pci_iomap(&dev, 0, 0);
    CHECK(regs && (readl(regs) & 0xffff) == 0xed);
    CHECK(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, dev.fd, 0) == MAP_FAILED &&
          errno == EACCES);
    struct irq irq;
    CHECK(ioctl(dev.fd, AKA_PCI_IRQ, dev.fd) == -1 && errno == EBADF);
    CHECK(!irq_stress(&dev));
    for (int i = 1; i <= 2; i++) {
        CHECK(!request_irq(&dev, &irq, acknowledge, &dev));
        CHECK(dispatch_irq(&irq, 0) == -ETIMEDOUT);
        CHECK(!ioctl(dev.fd, AKA_PCI_EDU_RAISE, i));
        int rc = dispatch_irq(&irq, 1500);
        if (rc != i) fprintf(stderr, "MSI result=%d status=%x\n", rc, readl(regs + 0x24 / 4));
        CHECK(rc == i);
        CHECK(!readl(regs + 0x24 / 4));
        free_irq(&dev, &irq);
        CHECK(ioctl(dev.fd, AKA_PCI_EDU_RAISE, i) == -1 && errno == EOPNOTSUPP);
    }
    CHECK(!munmap((void *)regs, 4096) && !close(dev.fd));
    CHECK(!recover_owner(SIGKILL) && !recover_owner(SIGSEGV));
    child = fork();
    CHECK(child >= 0);
    if (!child) _exit(exec_owner());
    CHECK(waitpid(child, &status, 0) == child && !status);
    CHECK(!restart_runtime());
    puts("drm ABI PASS MMIO and MSI, drop, storm, SIGKILL, SIGSEGV and restart");
    return 0;
}
