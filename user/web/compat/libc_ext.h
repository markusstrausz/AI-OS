#pragma once
/* Additions to the MariniOS libc needed by QuickJS, stb, brotli and musl's libm */
#include "libc.h"

#ifndef MARINIOS
#define MARINIOS 1
#endif
#ifndef CONFIG_VERSION
#define CONFIG_VERSION "2026-06-04"    /* of the bundled QuickJS */
#endif

#ifndef assert
#define assert(x) ((void)0)
#endif
#define EOF (-1)
typedef long ssize_t;
typedef long time_t;
typedef struct FILE FILE;
#define stdout ((FILE *)1)
#define stderr ((FILE *)2)
struct timeval { time_t tv_sec; long tv_usec; };
struct timezone { int tz; };
struct tm { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; long tm_gmtoff; };

static inline int marini_abs(int v) { return v < 0 ? -v : v; }
#undef abs
#define abs(x) marini_abs(x)

#define fprintf m_fprintf
#define vprintf m_vprintf
#define vfprintf m_vfprintf
#define fputs m_fputs
#define fputc m_fputc
#define fwrite m_fwrite
#define fflush m_fflush
#define gettimeofday m_gettimeofday
#define time m_time
#define localtime_r m_localtime_r
int     fprintf(FILE *f, const char *fmt, ...);
int     vprintf(const char *fmt, va_list ap);
int     vfprintf(FILE *f, const char *fmt, va_list ap);
int     fputs(const char *s, FILE *f);
int     fputc(int c, FILE *f);
#define putc(c, f) fputc(c, f)
size_t  fwrite(const void *p, size_t s, size_t n, FILE *f);
int     fflush(FILE *f);
void    abort(void) __attribute__((noreturn));
void   *memchr(const void *s, int c, size_t n);
size_t  strcspn(const char *s, const char *reject);
int     gettimeofday(struct timeval *tv, void *tz);
time_t  time(time_t *t);
struct tm *localtime_r(const time_t *t, struct tm *out);

#define alloca(n) __builtin_alloca(n)
typedef double double_t;
typedef float  float_t;

#define FE_TONEAREST 0
#define FE_UPWARD    1
#define FE_DOWNWARD  2
static inline int fesetround(int m) { (void)m; return 0; }

#undef  NAN
#undef  INFINITY
#define NAN       __builtin_nanf("")
#define INFINITY  __builtin_inff()
#define HUGE_VAL  __builtin_inf()
#define M_PI      3.14159265358979323846
#define FP_NAN 0
#define FP_INFINITE 1
#define FP_ZERO 2
#define FP_SUBNORMAL 3
#define FP_NORMAL 4
#define isnan(x)    __builtin_isnan(x)
#define isinf(x)    __builtin_isinf(x)
#define isfinite(x) __builtin_isfinite(x)
#define signbit(x)  __builtin_signbit(x)
#define fpclassify(x) __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)

/* musl libm (third_party/musl); prefixed so that the simpler libc versions stay as they are */
#define acos m_acos
#define acosh m_acosh
#define asin m_asin
#define asinh m_asinh
#define atan m_atan
#define atan2 m_atan2
#define atanh m_atanh
#define cbrt m_cbrt
#define ceil m_ceil
#define cos m_cos
#define cosh m_cosh
#define exp m_exp
#define exp2 m_exp2
#define expm1 m_expm1
#define fabs(x) __builtin_fabs(x)
#define floor m_floor
#define fmod m_fmod
#define hypot m_hypot
#define log m_log
#define log10 m_log10
#define log1p m_log1p
#define log2 m_log2
#define lrint m_lrint
#define pow m_pow
#define rint m_rint
#define round m_round
#define scalbn m_scalbn
#define sin m_sin
#define sinh m_sinh
#define sqrt m_sqrt
#define tan m_tan
#define tanh m_tanh
#define trunc m_trunc
double acos(double), acosh(double), asin(double), asinh(double), atan(double), atan2(double, double), atanh(double), cbrt(double),
    ceil(double), cos(double), cosh(double), exp(double), exp2(double), expm1(double), floor(double), fmod(double, double),
    hypot(double, double), log(double), log10(double), log1p(double), log2(double), pow(double, double), rint(double), round(double),
    scalbn(double, int), sin(double), sinh(double), sqrt(double), tan(double), tanh(double), trunc(double);
long lrint(double);
static inline double m_fmin(double a, double b) { return a != a ? b : b != b ? a : a < b ? a : b; }
static inline double m_fmax(double a, double b) { return a != a ? b : b != b ? a : a > b ? a : b; }
#define fmin m_fmin
#define fmax m_fmax
#define copysign(a, b) __builtin_copysign(a, b)
