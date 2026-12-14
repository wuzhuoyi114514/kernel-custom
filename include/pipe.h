#ifndef PIPE_H
#define PIPE_H

#include <stdint.h>
#include <stdbool.h>

#define PIPE_BUF_SIZE 4096

struct task;   /* forward decl (task_t is typedef of struct task) */

typedef struct pipe {
    uint8_t buf[PIPE_BUF_SIZE];
    uint32_t read_pos;
    uint32_t write_pos;
    int refcount;       /* number of open ends (read + write) */
    bool read_closed;
    bool write_closed;
    struct task *read_wait;   /* tasks blocked waiting for data/EOF  */
    struct task *write_wait;  /* tasks blocked waiting for space     */
} pipe_t;

pipe_t *pipe_alloc(void);
void pipe_ref(pipe_t *p);
void pipe_unref(pipe_t *p);
int pipe_read(pipe_t *p, uint8_t *buf, uint32_t size);
int pipe_write(pipe_t *p, const uint8_t *buf, uint32_t size);

#endif
