/* ESP-AT over a dedicated UART. The module owns association, DHCP and TCP. */
#include <ctype.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
static int fd;
static long now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC,&ts);
    return ts.tv_sec*1000+ts.tv_nsec/1000000;
}
static int send_bytes(const char *str) {
    size_t n=strlen(str);
    long end=now()+3000;
    while(n && now()<end) {
        int r=write(fd,str,n);
        if (r>0) { str+=r;n-=r; }
        else if (r<0 && errno!=EAGAIN) return 0;
        else usleep(10000);
    }
    return !n;
}
static int byte(long end) {
    unsigned char c;
    while(now()<end) {
        int n=read(fd,&c,1);
        if(n==1) return c;
        if(n<0 && errno!=EAGAIN) break;
        usleep(10000);
    }
    return -1;
}
static int response(const char *cmd,const char *match,int show) {
    if(!send_bytes(cmd) || !send_bytes("\r\n")) return 0;
    char row[256]; size_t n=0;
    long end=now()+(!strncmp(cmd,"AT+CWJAP=",9)?30000:5000);
    for (;;) {
        int c=byte(end);
        if(c<0) return 0;
        if (c=='>' && !strcmp(match,">")) return 1;
        if (c=='\r') continue;
        if (c!='\n') { if(n+1<sizeof row) row[n++]=c;continue; }
        row[n]=0;n=0;
        if (!strcmp(row,match)) return 1;
        if (!strcmp(row,"ERROR") || !strcmp(row,"FAIL")) return 0;
        if(show && row[0]=='+') puts(row);
    }
}
static int fetch(const char *host) {
    for (const char *p=host;*p;p++) if(!isalnum((unsigned char)*p) && *p!='.' && *p!='-') return 0;
    if(!*host || strlen(host)>120) return 0;
    char cmd[192],req[240];
    snprintf(cmd,sizeof cmd,"AT+CIPSTART=\"TCP\",\"%s\",80",host);
    if(!response("AT+CIPMUX=0","OK",0) || !response(cmd,"OK",0)) return 0;
    snprintf(req,sizeof req,"GET / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n",host);
    snprintf(cmd,sizeof cmd,"AT+CIPSEND=%zu",strlen(req));
    if(!response(cmd,">",0) || !send_bytes(req)) return 0;
    long end=now()+15000;
    char prefix[16]={0}; unsigned total=0;
    for(;;) {
        int c=byte(end); if(c<0) return 0;
        memmove(prefix,prefix+1,14);prefix[14]=c;
        if(!strcmp(prefix+9,"CLOSED")) return total>0;
        if(strcmp(prefix+10,"+IPD,")) continue;
        unsigned length=0;
        while((c=byte(end))>='0' && c<='9') {
            length=length*10+c-'0'; if(length>65535) return 0;
        }
        if(c!=':' || total+length>1048576) return 0;
        total+=length;
        while(length--) {c=byte(end);if(c<0) return 0;putchar(c);}
    }
}
static int join(const char *ssid) {
    if (!*ssid || strlen(ssid)>32 || strpbrk(ssid,"\r\n\"\\,")) return 0;
    char key[64],cmd[128]; size_t n=0;
    printf("Wi-Fi password: ");fflush(stdout);
    char c;
    while(read(0,&c,1)==1 && c!='\n') {
        if(c==8 || c==127) { if(n) n--;continue; }
        if(n==63 || c<32 || strchr("\"\\,",c)) return 0;
        key[n++]=c;
    }
    putchar('\n');key[n]=0;
    snprintf(cmd,sizeof cmd,"AT+CWJAP=\"%s\",\"%s\"",ssid,key);
    explicit_bzero(key,sizeof key);
    int result=response("AT+CWMODE=1","OK",0) && response(cmd,"OK",0);
    explicit_bzero(cmd,sizeof cmd);
    return result;
}
int main(int argc,char **argv) {
    if (argc<2 || argc>3) {
        puts("usage: wifi|wlan status | scan | join SSID | leave | get HOST");
        return 2;
    }
    fd=open("/dev/ttyS1",O_RDWR|O_NONBLOCK);
    if(fd<0) {perror("COM2");return 1;}
    int ok=response("AT","OK",0) && response("ATE0","OK",0);
    if (ok && argc==2 && !strcmp(argv[1],"status")) ok=response("AT+CWJAP?","OK",1) && response("AT+CIFSR","OK",1);
    else if (ok && argc==2 && !strcmp(argv[1],"scan"))
        ok=response("AT+CWMODE=1","OK",0) && response("AT+CWLAP","OK",1);
    else if (ok && argc==2 && !strcmp(argv[1],"leave")) ok=response("AT+CWQAP","OK",0);
    else if (ok && argc==3 && !strcmp(argv[1],"join")) ok=join(argv[2]);
    else if (ok && argc==3 && !strcmp(argv[1],"get")) ok=fetch(argv[2]);
    else ok=0;
    puts(ok ? "wifi: OK" : "wifi: command failed or timed out");
    return !ok;
}
