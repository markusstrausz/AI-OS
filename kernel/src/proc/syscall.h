#ifndef AIOS_SYSCALL_H
#define AIOS_SYSCALL_H

#include <stddef.h>
#include <stdint.h>
#include "../cpu/idt.h"

#define SYS_WRITE       1
#define SYS_YIELD       2
#define SYS_SLEEP       3
#define SYS_GETPID      4
#define SYS_UPTIME      5
#define SYS_OPEN        6
#define SYS_READ        7
#define SYS_CLOSE       8
#define SYS_LSEEK       9
#define SYS_STAT        10
#define SYS_READDIR     11
#define SYS_MKDIR       12
#define SYS_UNLINK      13
#define SYS_SBRK        14
#define SYS_AUDIO_BEEP  15
#define SYS_RAND        16
#define SYS_PROC_ALIVE  17
#define SYS_AUDIO_PCM   18
#define SYS_AUDIO_CTRL  19

#define SYS_WIN_CREATE  20
#define SYS_WIN_PRESENT 21
#define SYS_WIN_EVENT   22
#define SYS_WIN_CLOSE   23
#define SYS_CLIP_SET    24
#define SYS_CLIP_GET    25

#define SYS_NET_DNS     30
#define SYS_NET_CONNECT 31
#define SYS_NET_SEND    32
#define SYS_NET_RECV    33
#define SYS_NET_CLOSE   34
#define SYS_NET_HTTP    35
#define SYS_STREAM_OPEN  36  /* (host, port | tls << 16) -> id or < 0 */
#define SYS_STREAM_SEND  37  /* (id, buf, len) */
#define SYS_STREAM_RECV  38  /* (id, buf, cap | timeout_ms << 32) -> bytes, 0 end, -2 timeout */
#define SYS_STREAM_CLOSE 39
#define SYS_NET_STRERROR 40  /* (code, buf, cap) */

#define SYS_TIME         41  /* () -> Unix time in seconds */
#define SYS_DISK_READY   42  /* () -> 1 if /disk is a mounted drive, 0 if it only lives in RAM */
#define SYS_WIN_RESIZE  43  /* (handle, w<<16|h, &va) new picture size; (handle, 0, min_w<<16|min_h) = can draw in any size */
#define SYS_GETUID      44
#define SYS_GETGID      45
#define SYS_EXIT        60

#define SYS_O_RDONLY    0x000
#define SYS_O_WRONLY    0x001
#define SYS_O_RDWR      0x002
#define SYS_O_CREAT     0x040
#define SYS_O_TRUNC     0x200
#define SYS_O_APPEND    0x400

typedef struct {
    uint32_t type;   /* 1=file, 2=dir */
    uint64_t size;
} SysStat;

typedef struct {
    char     name[64];
    uint32_t type;   /* 1=file, 2=dir */
    uint64_t size;
} SysDirent;

typedef struct {
    uint64_t url_ptr;
    uint64_t out_ptr;
    uint64_t out_cap;
    uint64_t out_len_ptr;
} SysHttpReq;

void     syscall_init(void);
void     syscall_set_gui_enabled(int enabled);
void     syscall_set_kstack(uint64_t ktop);
int      syscall_msr_enabled(void);
void     syscall_set_stdout_cap(uint32_t pid, char *buf, size_t cap, size_t *len_out);
void     term_out_push(const char *str);
int      term_out_pop_char(char *ch_out);
void     term_in_push(char ch);
void     term_in_push_str(const char *str);
int      term_in_pop_char(char *ch_out);
void     term_set_fg_pid(uint32_t pid);
uint32_t term_get_fg_pid(void);

#endif
