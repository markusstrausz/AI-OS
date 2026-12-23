#ifndef AIOS_LIBC_H
#define AIOS_LIBC_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#define O_RDONLY 0x000
#define O_WRONLY 0x001
#define O_RDWR   0x002
#define O_CREAT  0x040
#define O_TRUNC  0x200
#define O_APPEND 0x400

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

#define KEY_UP    0x11
#define KEY_DOWN  0x12
#define KEY_LEFT  0x13
#define KEY_RIGHT 0x14
#define KEY_HOME  0x1C
#define KEY_END   0x1D
#define KEY_PGUP  0x1E
#define KEY_PGDN  0x1F
#define KEY_ZOOM_IN   0x80  /* Ctrl with + - 0 */
#define KEY_ZOOM_OUT  0x81
#define KEY_ZOOM_NONE 0x82
/* Ctrl+Q/R/S/T: their usual codes 17..20 are the cursor keys */
#define KEY_CTRL_Q    0x84
#define KEY_CTRL_R    0x85
#define KEY_CTRL_S    0x86
#define KEY_CTRL_T    0x87
/* Cursor keys with Shift (0x88..0x8F) and Ctrl (0x90..0x97): up down left right home
 * end pgup pgdn. uwin_poll() reports them as plain cursor keys unless uwin_all_keys is set. */
#define KEY_SHIFTED   0x88
#define KEY_CTRLED    0x90
extern int uwin_all_keys;

#define EV_NONE   0
#define EV_KEY    1
#define EV_MOUSE  2
#define EV_CLOSE  3
#define EV_WHEEL  4
#define EV_MOVE   5   /* pointer moved; btn = buttons that are held */
#define EV_UP     6   /* left button released */
#define EV_RESIZE 7   /* window has a new size; win->w, win->h and win->fb are already changed */

typedef struct {
    uint32_t type;
    int32_t  x;
    int32_t  y;
    uint32_t key;
    uint32_t btn;
} WinEvent;

typedef struct {
    uint32_t type;   /* 1=file, 2=dir */
    uint64_t size;
} FileStat;

typedef struct {
    char     name[64];
    uint32_t type;   /* 1=file, 2=dir */
    uint64_t size;
} DirEntry;

typedef struct {
    int       handle;
    int32_t   w, h;
    uint32_t *fb;
} UWindow;

/* Raw syscalls */
int64_t  sys_write(int fd, const void *buf, size_t len);
int64_t  sys_read(int fd, void *buf, size_t len);
int      sys_open(const char *path, int flags);
int      sys_close(int fd);
int64_t  sys_lseek(int fd, int64_t offset, int whence);
int      sys_stat(const char *path, FileStat *st);
int      sys_readdir(const char *path, DirEntry *out, int max_cnt);
int      sys_mkdir(const char *path);
int      sys_unlink(const char *path);
void    *sys_sbrk(int64_t inc);
void     sys_yield(void);
void     sys_sleep(uint64_t ms);
uint64_t sys_getpid(void);
uint64_t sys_uptime(void);
int      sys_disk_ready(void);           /* 1: files in /disk survive a restart */
int64_t  sys_time(void);                 /* Unix time in seconds, -1 if there is no clock */
void     sys_audio_beep(uint32_t freq_hz, uint32_t ms);
int      sys_audio_pcm(const int16_t *samples, uint32_t frames, uint32_t rate, uint32_t channels);
int      sys_audio_busy(void);
void     sys_audio_stop(void);
void     sys_audio_set_vol(uint32_t vol_0_100);
int      sys_audio_has_ac97(void);
int      sys_clip_set(const char *txt, size_t len);
int      sys_clip_get(char *out, size_t cap);
int      sys_proc_alive(uint64_t pid);
int      sys_waitpid(uint64_t pid, uint32_t timeout_ms);
uint64_t sys_rand(void);
void     sys_exit(int code) __attribute__((noreturn));

int      sys_net_dns(const char *host, uint32_t *ip_out);
int      sys_net_connect(uint32_t ip, uint16_t port);
int      sys_net_send(int sock, const void *buf, size_t len);
int      sys_net_recv(int sock, void *buf, size_t cap);
void     sys_net_close(int sock);
int      sys_net_http_get(const char *url, char *out, size_t cap, size_t *len_out);

/* Byte streams, optionally with authenticated TLS. recv: > 0 bytes, 0 end, -2 nothing yet */
int      sys_stream_open(const char *host, int port, int use_tls);
int      sys_stream_send(int id, const void *buf, size_t len);
int      sys_stream_recv(int id, void *buf, size_t cap, uint32_t timeout_ms);
void     sys_stream_close(int id);
int      sys_net_strerror(int code, char *out, size_t cap);

/* Standard allocator & memory */
void *malloc(size_t size);
void  free(void *ptr);
void *calloc(size_t count, size_t size);
void *realloc(void *ptr, size_t new_size);
size_t malloc_usable_size(void *ptr);

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int   memcmp(const void *a, const void *b, size_t n);

/* Strings & numbers */
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strstr(const char *hay, const char *needle);
char  *strdup(const char *s);
int    atoi(const char *s);
int64_t strtoll_simple(const char *s, char **endptr, int base);
double strtod_simple(const char *s, char **endptr);

/* Stdio */
int  vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);
int  snprintf(char *buf, size_t cap, const char *fmt, ...);
int  printf(const char *fmt, ...);
int  puts(const char *s);
int  putchar(int c);
int  getchar(void);
char *fgets_stdin(char *buf, int cap);

/* Math */
double fabs(double x);
double floor(double x);
double ceil(double x);
double sqrt(double x);
double sin(double x);
double cos(double x);
double pow(double base, double exp);
double fmod(double a, double b);

/* 2D Window Graphics API */
int  uwin_open(UWindow *win, const char *title, int32_t w, int32_t h);
void uwin_clear(UWindow *win, uint32_t rgb);
void uwin_pixel(UWindow *win, int32_t x, int32_t y, uint32_t rgb);
void uwin_rect(UWindow *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb);
void uwin_rect_outline(UWindow *win, int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb);
void uwin_circle(UWindow *win, int32_t cx, int32_t cy, int32_t r, uint32_t rgb);
void uwin_text(UWindow *win, int32_t x, int32_t y, uint32_t fg, uint32_t scale, const char *s);
void uwin_flush(UWindow *win);
/* After opening: the program can draw in any size and wants EV_RESIZE. Without this call
 * the desktop scales the picture. */
void uwin_resizable(UWindow *win, int32_t min_w, int32_t min_h);
int  uwin_poll(UWindow *win, WinEvent *ev);
void uwin_destroy(UWindow *win);

int  sys_clip_set(const char *text, size_t len);
int  sys_clip_get(char *out, size_t cap);

#endif
