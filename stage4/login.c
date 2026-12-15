/* Supervised login owns the single interactive console. No passwords in the seed image. */
#define _GNU_SOURCE
#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

struct account { char name[32], home[128]; unsigned uid, gid; };
static int line(const char *prompt, char *buf, unsigned cap, int echo) {
    fputs(prompt, stdout);
    unsigned len = 0;
    int overflow = 0;
    for (;;) {
        char ch;
        if (read(0, &ch, 1) != 1) return 0;
        if (ch == '\n' || ch == '\r') break;
        if (ch == 8 || ch == 127) {
            if (len) { len--; if (echo) fputs("\b \b", stdout); }
        } else if (ch >= 32 && ch <= 126) {
            if (len+1 == cap) overflow = 1;
            else { buf[len++] = ch; if (echo) putchar(ch); }
        }
    }
    putchar('\n'); buf[len] = 0;
    return !overflow && len;
}
static int account(const char *name, struct account *user) {
    FILE *fp = fopen("/etc/passwd", "r");
    if (!fp) return 0;
    char row[512];
    int ok = 0;
    while (fgets(row, sizeof row, fp)) {
        if (sscanf(row,"%31[^:]:x:%u:%u:%*[^:]:%127[^:]", user->name, &user->uid, &user->gid,
                   user->home) == 4 && !strcmp(user->name, name) && user->home[0]=='/') {
            ok = 1; break;
        }
    }
    fclose(fp);
    return ok;
}
static int enroll(FILE *fp, const char *name) {
    char password[128], again[128], random[16], salt[CRYPT_GENSALT_OUTPUT_SIZE];
    printf("Choose a password for %s (8+ characters)\n", name);
    int ok = line("New password: ",password,sizeof password,0) && strlen(password)>=8 &&
             line("Repeat password: ",again,sizeof again,0) && !strcmp(password,again) &&
             getrandom(random,sizeof random,0)==sizeof random &&
             crypt_gensalt_rn("$6$", 10000, random, sizeof random, salt, sizeof salt);
    char *hash = ok ? crypt(password,salt) : NULL;
    explicit_bzero(password,sizeof password); explicit_bzero(again,sizeof again);
    return hash && hash[0]=='$' && fprintf(fp,"%s:%s\n",name,hash)>0;
}
static int first_boot(void) {
    struct stat st;
    if (stat("/etc/shadow",&st)==0) return !st.st_uid && !(st.st_mode & 077);
    if (errno != ENOENT || access("/etc/first-boot",F_OK)) return 0;
    umask(077);
    FILE *fp = fopen("/etc/shadow.new","w");
    if (!fp) return 0;
    int ok = enroll(fp,"root") && enroll(fp,"user");
    if (fclose(fp) || !ok || rename("/etc/shadow.new","/etc/shadow")) {
        unlink("/etc/shadow.new"); return 0;
    }
    unlink("/etc/first-boot"); sync();
    return 1;
}
static int verify(const char *name, char *password) {
    FILE *fp=fopen("/etc/shadow","r");
    if (!fp) return 0;
    char row[512]; int valid=0;
    while (fgets(row,sizeof row,fp)) {
        char *hash=strchr(row,':');
        if (!hash) continue;
        *hash++=0;
        if (strcmp(row,name) || strncmp(hash,"$6$",3)) continue;
        hash[strcspn(hash,"\n")]=0;
        char *result=crypt(password,hash);
        if (result && strlen(result)==strlen(hash)) {
            unsigned diff=0;
            for (size_t i=0;hash[i];i++) diff |= hash[i]^result[i];
            valid = diff==0;
        }
        break;
    }
    fclose(fp); return valid;
}
int main(void) {
    if (getppid()!=1 || getuid()) return 1;
    setbuf(stdout,NULL);
    puts("AkaOS  /  local console");
    while (!first_boot()) { puts("Account setup failed. Retrying."); sleep(1); }
    for (;;) {
        char name[32], password[128]; struct account user;
        if (!line("login: ",name,sizeof name,1)) continue;
        int ok=line("Password: ",password,sizeof password,0) && verify(name,password) && account(name,&user);
        explicit_bzero(password,sizeof password);
        if (!ok) { puts("Login incorrect"); sleep(1); continue; }
        umask(022);
        if (setgid(user.gid) || setuid(user.uid) || chdir(user.home)) return 1;
        setenv("HOME",user.home,1); setenv("USER",user.name,1); setenv("LOGNAME",user.name,1);
        execl("/bin/sh","sh",(char *)NULL);
        perror("login: exec shell");
        return 1;
    }
}
