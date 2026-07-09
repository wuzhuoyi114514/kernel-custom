#ifndef TTY_H
#define TTY_H

#define TTY_LINE_SIZE 256

void tty_init(void);
int  tty_read(char *buf, int len);
char tty_read_raw(void);
void tty_write(const char *buf, int len);

#endif
