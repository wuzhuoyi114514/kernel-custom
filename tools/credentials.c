/* Linux ABI regression, installed only on disposable Stage4 test disks. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { dprintf(2, "credentials FAIL line %d errno %d\n", __LINE__, errno); _exit(1); } } while (0)
static const char *self;
static void ids(uid_t r, uid_t e, uid_t s, gid_t gr, gid_t ge, gid_t gs) {
    uid_t a, b, c;
    gid_t d, f, g;
    CHECK(!getresuid(&a, &b, &c) && a == r && b == e && c == s);
    CHECK(!getresgid(&d, &f, &g) && d == gr && f == ge && g == gs);
    CHECK(getuid() == r && geteuid() == e && getgid() == gr && getegid() == ge);
}
static void wait_ok(pid_t pid) {
    int status;
    CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && !WEXITSTATUS(status));
}
static void unprivileged(void) {
    gid_t list[] = {1000, 27};
    CHECK(!setgroups(2, list) && !setgid(1000) && !setuid(1000));
    ids(1000, 1000, 1000, 1000, 1000, 1000);
    CHECK(setuid(0) == -1 && errno == EPERM);
    CHECK(seteuid(0) == -1 && errno == EPERM);
    CHECK(setreuid(-1, 0) == -1 && errno == EPERM);
    CHECK(setresuid(-1, -1, 0) == -1 && errno == EPERM);
    CHECK(setgid(0) == -1 && errno == EPERM);
    CHECK(setresgid(0, 0, 0) == -1 && errno == EPERM);
    CHECK(setgroups(0, NULL) == -1 && errno == EPERM);
    CHECK(setuid(65535) == -1 && errno == EINVAL);
    CHECK(getgroups(0, NULL) == 2);
    CHECK(getgroups(1, list) == -1 && errno == EINVAL);
    CHECK(getgroups(2, list) == 2 && list[0] == 1000 && list[1] == 27);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) { ids(1000,1000,1000,1000,1000,1000); CHECK(getgroups(2,list)==2); _exit(0); }
    wait_ok(pid);
    int fd = open("/tmp/cred-group", O_RDONLY);
    CHECK(fd >= 0);
    close(fd);
    CHECK(access("/tmp/cred-group", R_OK) == 0);
    CHECK(chmod("/tmp/cred-group", 0777) == -1 && errno == EPERM);
    CHECK(chown("/tmp/cred-owned", 0, -1) == -1 && errno == EPERM);
    CHECK(!chown("/tmp/cred-owned", -1, 27));
    CHECK(chown("/tmp/cred-owned", -1, 28) == -1 && errno == EPERM);
    CHECK(!chmod("/tmp/cred-owned", 06770));
    fd = open("/tmp/cred-owned", O_WRONLY);
    CHECK(fd >= 0 && write(fd,"x",1) == 1);
    struct stat st;
    CHECK(!fstat(fd, &st) && !(st.st_mode & 06000));
    CHECK(!fchmod(fd, 06770) && !ftruncate(fd, 0));
    CHECK(!fstat(fd, &st) && !(st.st_mode & 06000));
    close(fd);
    CHECK(!chmod("/tmp/cred-owned", 06770));
    fd = open("/tmp/cred-owned", O_WRONLY | O_TRUNC);
    CHECK(fd >= 0 && !fstat(fd, &st) && !(st.st_mode & 06000));
    close(fd);
}
static void saved(void) {
    CHECK(!setresgid(1000, 1000, 0) && !setresuid(1000, 1000, 0));
    ids(1000,1000,0,1000,1000,0);
    CHECK(!setuid(0));
    ids(1000,0,0,1000,1000,0);
    CHECK(!setuid(1000));
    ids(1000,1000,1000,1000,1000,0);
    CHECK(setuid(0) == -1 && errno == EPERM);
    CHECK(!setgid(0));
    CHECK(!setresgid(1000,1000,1000));
    CHECK(setgid(0) == -1 && errno == EPERM);
}
static void reids(void) {
    CHECK(!setreuid(1000,0));
    ids(1000,0,0,0,0,0);
    CHECK(!setreuid(-1,1000));
    ids(1000,1000,0,0,0,0);
    CHECK(!setreuid(-1,0));
    CHECK(!setreuid(1000,1000));
    ids(1000,1000,1000,0,0,0);
    CHECK(setreuid(-1,0) == -1 && errno == EPERM);
}
static void signaling(void) {
    int pipefd[2];
    CHECK(!pipe(pipefd));
    pid_t target=fork(); CHECK(target>=0);
    if (!target) {
        close(pipefd[0]);
        CHECK(!setresuid(1000,0,0) && write(pipefd[1],"x",1)==1);
        for (;;) pause();
    }
    close(pipefd[1]);
    char byte;
    CHECK(read(pipefd[0],&byte,1)==1); close(pipefd[0]);
    for (uid_t uid=1000;uid<=1001;uid++) {
        pid_t sender=fork(); CHECK(sender>=0);
        if (!sender) {
            CHECK(!setuid(uid));
            if (uid==1000) CHECK(!kill(target,0));
            else CHECK(kill(target,0)==-1 && errno==EPERM);
            _exit(0);
        }
        wait_ok(sender);
    }
    int status;
    CHECK(!kill(target,SIGKILL) && waitpid(target,&status,0)==target && WIFSIGNALED(status));
}
static void copied(const char *path, uid_t uid, gid_t gid, mode_t mode) {
    int in = open(self,O_RDONLY), out = open(path,O_WRONLY|O_CREAT|O_EXCL,0700);
    CHECK(in >= 0 && out >= 0);
    char buffer[4096];
    ssize_t n;
    while ((n=read(in,buffer,sizeof buffer)) > 0) CHECK(write(out,buffer,n)==n);
    CHECK(n==0 && !close(in) && !fchown(out,uid,gid) && !fchmod(out,mode) && !close(out));
}
static void exec_child(const char *path, const char *mode, uid_t uid) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (!pid) {
        CHECK(!setgroups(0,NULL) && !setgid(1000) && !setuid(uid));
        CHECK(!setenv("LD_PRELOAD","/missing-setuid-test.so",1));
        CHECK(!setenv("LD_LIBRARY_PATH","/tmp",1));
        execl(path,path,mode,(char *)NULL);
        _exit(1);
    }
    wait_ok(pid);
}
int main(int argc, char **argv) {
    if (argc == 2) {
        CHECK(getauxval(AT_SECURE) == (unsigned long)(strcmp(argv[1],"reset") != 0));
        CHECK(!getenv("LD_PRELOAD") && !getenv("LD_LIBRARY_PATH"));
        if (!strcmp(argv[1],"setuid")) {
            ids(1000,0,0,1000,27,27);
            CHECK(getauxval(AT_UID)==1000 && getauxval(AT_EUID)==0);
            CHECK(getauxval(AT_GID)==1000 && getauxval(AT_EGID)==27);
            CHECK(access("/etc/shadow",R_OK)==-1 && errno==EACCES);
            int fd=open("/etc/shadow",O_RDONLY);
            CHECK(fd>=0); close(fd);
            CHECK(!setgid(1000) && !setuid(1000));
            CHECK(setuid(0)==-1 && errno==EPERM);
            CHECK(setgid(27)==-1 && errno==EPERM);
        } else if (!strcmp(argv[1],"root-drop")) ids(0,1000,1000,1000,1000,1000);
        else if (!strcmp(argv[1],"setgid")) ids(1000,1000,1000,1000,27,27);
        else if (!strcmp(argv[1],"inherited")) {
            ids(1000,0,0,1000,1000,1000);
            pid_t pid=fork(); CHECK(pid>=0);
            if (!pid) { ids(1000,0,0,1000,1000,1000); _exit(0); }
            wait_ok(pid);
        } else if (!strcmp(argv[1],"reset")) {
            ids(1000,1000,1000,1000,1000,1000);
            CHECK(seteuid(0)==-1 && errno==EPERM);
        } else CHECK(0);
        return 0;
    }
    CHECK(!getuid() && !geteuid());
    self=argv[0];
    gid_t many[33]={0};
    CHECK(setgroups(33,many)==-1 && errno==EINVAL);
    CHECK(syscall(SYS_setgroups,1,(void *)1)==-1 && errno==EFAULT);
    gid_t bad=65535;
    CHECK(setgroups(1,&bad)==-1 && errno==EINVAL);
    int fd=open("/tmp/cred-group",O_WRONLY|O_CREAT|O_EXCL,0640);
    CHECK(fd>=0 && !fchown(fd,0,27) && !close(fd));
    fd=open("/tmp/cred-owned",O_WRONLY|O_CREAT|O_EXCL,0600);
    CHECK(fd>=0 && !fchown(fd,1000,1000) && !close(fd));
    fd=open("/tmp/cred-invalid",O_WRONLY|O_CREAT|O_EXCL,0600);
    CHECK(fd>=0 && write(fd,"bad ELF",7)==7 && !fchmod(fd,04755) && !close(fd));
    pid_t failed=fork(); CHECK(failed>=0);
    if (!failed) {
        CHECK(!setgid(1000) && !setuid(1000));
        char *args[]={"/tmp/cred-invalid",NULL};
        CHECK(execv(args[0],args)==-1 && errno==ENOEXEC);
        ids(1000,1000,1000,1000,1000,1000);
        _exit(0);
    }
    wait_ok(failed);
    void (*tests[])(void)={unprivileged,saved,reids,signaling};
    for (unsigned i=0;i<sizeof tests/sizeof *tests;i++) {
        pid_t pid=fork(); CHECK(pid>=0);
        if (!pid) { tests[i](); _exit(0); }
        wait_ok(pid);
    }
    copied("/tmp/cred-setid",0,27,06755);
    exec_child("/tmp/cred-setid","setuid",1000);
    copied("/tmp/cred-setgid",0,27,02755);
    exec_child("/tmp/cred-setgid","setgid",1000);
    copied("/tmp/cred-root-drop",1000,1000,04755);
    exec_child("/tmp/cred-root-drop","root-drop",0);
    pid_t pid=fork(); CHECK(pid>=0);
    if (!pid) {
        CHECK(!setgid(1000) && !setresuid(1000,0,0));
        execl(self,self,"inherited",(char *)NULL); _exit(1);
    }
    wait_ok(pid);
    pid=fork(); CHECK(pid>=0);
    if (!pid) {
        CHECK(!setgid(1000) && !setresuid(1000,1000,0));
        execl(self,self,"reset",(char *)NULL); _exit(1);
    }
    wait_ok(pid);
    struct stat st;
    CHECK(!chown("/tmp/cred-setid",1000,1000));
    CHECK(!stat("/tmp/cred-setid",&st) && !(st.st_mode & 06000));
    const char *files[]={"cred-group","cred-owned","cred-invalid","cred-setid","cred-setgid","cred-root-drop"};
    for (unsigned i=0;i<sizeof files/sizeof *files;i++) {
        char path[128]; snprintf(path,sizeof path,"/tmp/%s",files[i]); CHECK(!unlink(path));
    }
    puts("credentials PASS IDs, saved IDs, fork/exec, groups, set-ID clearing and secure loader");
    return 0;
}
