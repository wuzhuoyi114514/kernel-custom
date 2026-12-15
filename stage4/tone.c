#include <fcntl.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc,char **argv) {
    int hz=argc>1 ? atoi(argv[1]) : 440;
    if (argc>2 || hz<40 || hz>10000) { puts("usage: tone [40..10000 Hz]"); return 1; }
    int fd=open("/dev/dsp",O_WRONLY);
    if (fd<0) {perror("/dev/dsp");return 1;}
    int16_t samples[1920];
    for (int i=0;i<25;i++) {
        for (int j=0;j<960;j++) {
            int phase=((i*960+j)*hz)%48000;
            samples[2*j]=samples[2*j+1]=(abs(phase-24000)-12000)/2;
        }
        if (write(fd,samples,sizeof(samples))!=sizeof(samples)) {perror("PCM");return 1;}
    }
    close(fd);
    return 0;
}
