/* Supervised login owns the single interactive console. No passwords in the seed image. */
#define _GNU_SOURCE
#include "userdb.h"
static int enroll(FILE *fp, const char *name) {
    char password[128], again[128], hash[256];
    printf("Choose a password for %s (8+ characters)\n", name);
    int ok = udb_read_line("New password: ",password,sizeof password,0) && strlen(password)>=8 &&
             udb_read_line("Repeat password: ",again,sizeof again,0) && !strcmp(password,again) &&
             !udb_password_hash(password, hash, sizeof hash);
    explicit_bzero(password,sizeof password); explicit_bzero(again,sizeof again);
    return ok && fprintf(fp,"%s:%s\n",name,hash)>0;
}
static int first_boot(void) {
    struct stat st;
    if (stat("/etc/shadow",&st)==0) return !st.st_uid && !(st.st_mode & 077);
    if (errno != ENOENT || access("/etc/first-boot",F_OK)) return 0;
    if (udb_lock()) return 0;
    char temporary[] = "/etc/shadow.XXXXXX";
    int fd = mkstemp(temporary);
    FILE *fp = fd < 0 ? NULL : fdopen(fd, "w");
    if (!fp) {
        if (fd >= 0) { close(fd); unlink(temporary); }
        udb_unlock();
        return 0;
    }
    int ok = enroll(fp,"root") && enroll(fp,"user");
    if (fflush(fp) || fsync(fd)) ok = 0;
    if (fclose(fp) || !ok || rename(temporary,"/etc/shadow")) {
        unlink(temporary); udb_unlock(); return 0;
    }
    unlink("/etc/first-boot"); sync();
    udb_unlock();
    return 1;
}
int main(void) {
    if (getppid()!=1 || getuid()) return 1;
    setbuf(stdout,NULL);
    puts("AkaOS  /  local console");
    while (!first_boot()) { puts("Account setup failed. Retrying."); sleep(1); }
    for (;;) {
        char name[64], password[128]; struct udb_user user;
        if (!udb_read_line("login: ",name,sizeof name,1)) continue;
        int ok=udb_read_line("Password: ",password,sizeof password,0) &&
               udb_verify_password(name,password) && udb_user(name,&user);
        explicit_bzero(password,sizeof password);
        if (!ok) { puts("Login incorrect"); sleep(1); continue; }
        umask(022);
        if (udb_become(&user) || chdir(user.home)) return 1;
        setenv("HOME",user.home,1); setenv("USER",user.name,1); setenv("LOGNAME",user.name,1);
        setenv("SHELL",user.shell,1);
        setenv("GIT_PAGER","cat",0);
        execl(user.shell,user.shell,(char *)NULL);
        perror("login: exec shell");
        return 1;
    }
}
