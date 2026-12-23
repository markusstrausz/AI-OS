#include "shell/shell.h"

#include "cpu/acpi.h"
#include "cpu/power.h"
#include "cpu/smp.h"
#include "dev/cc.h"
#include "dev/cfg.h"
#include "dev/clip.h"
#include "dev/crash.h"
#include "drivers/ahci.h"
#include "drivers/audio.h"
#include "drivers/fb.h"
#include "drivers/hda.h"
#include "drivers/nvme.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "drivers/xhci.h"
#include "fs/fat32.h"
#include "fs/usbvol.h"
#include "fs/tar.h"
#include "fs/vfs.h"
#include "net/gemini.h"
#include "net/httpd.h"
#include "net/net.h"
#include "lib/kstring.h"
#include "lib/png.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "proc/elf.h"
#include "proc/syscall.h"
#include "sched/sched.h"

extern const uint8_t embedded_bootx64_efi[];
extern const uint64_t embedded_bootx64_efi_size;
extern int kernel_live_image(const void **data_out, size_t *size_out);
extern int kernel_live_initrd(const void **data_out, size_t *size_out);

static void sh_puts(ShellState *st, const char *s) {
    if (st && st->print && s) {
        st->print(s, st->ctx);
    }
}

static const char *g_pipe_in = NULL;
static size_t      g_pipe_in_len = 0;
static int         g_bg_exec = 0;

typedef struct {
    char key[24];
    char val[64];
} ShellEnvVar;

static ShellEnvVar g_env[16] = {
    { "OS",   "MariniOS" },
    { "USER", "root" },
    { "HOME", "/home" },
    { "PATH", "/bin;/home;/disk" }
};
static int g_env_cnt = 4;

static const char *env_get(const char *k) {
    for (int i = 0; i < g_env_cnt; ++i) {
        if (kstrcmp(g_env[i].key, k) == 0) return g_env[i].val;
    }
    return NULL;
}

static void env_set(const char *k, const char *v) {
    if (!k || !k[0]) return;
    for (int i = 0; i < g_env_cnt; ++i) {
        if (kstrcmp(g_env[i].key, k) == 0) {
            kstrncpy(g_env[i].val, v ? v : "", sizeof(g_env[i].val));
            return;
        }
    }
    if (g_env_cnt < 16) {
        kstrncpy(g_env[g_env_cnt].key, k, sizeof(g_env[g_env_cnt].key));
        kstrncpy(g_env[g_env_cnt].val, v ? v : "", sizeof(g_env[g_env_cnt].val));
        g_env_cnt++;
    }
}

static void expand_env_vars(const char *in, char *out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < cap; ) {
        if (in[i] == '$' && ((in[i + 1] >= 'A' && in[i + 1] <= 'Z') ||
                             (in[i + 1] >= 'a' && in[i + 1] <= 'z') ||
                             in[i + 1] == '_')) {
            char name[24];
            size_t k = 0;
            i++;
            while (in[i] && ((in[i] >= 'A' && in[i] <= 'Z') || (in[i] >= 'a' && in[i] <= 'z') ||
                             (in[i] >= '0' && in[i] <= '9') || in[i] == '_')) {
                if (k + 1 < sizeof(name)) name[k++] = in[i];
                i++;
            }
            name[k] = '\0';
            const char *val = env_get(name);
            if (val) {
                while (*val && j + 1 < cap) out[j++] = *val++;
            }
        } else {
            out[j++] = in[i++];
        }
    }
    out[j] = '\0';
}

typedef struct {
    char  *buf;
    size_t len;
    size_t cap;
} ShellCap;

static void cap_print_fn(const char *s, void *ctx) {
    ShellCap *c = (ShellCap *)ctx;
    if (!c || !c->buf || !s) return;
    while (*s && c->len + 1 < c->cap) {
        c->buf[c->len++] = *s++;
    }
    c->buf[c->len] = '\0';
}

static void exec_user_capture(ShellState *st, int pid) {
    if (pid <= 0 || !st || st->print != cap_print_fn) return;
    char *ubuf = (char *)kmalloc(4096);
    if (!ubuf) return;
    size_t ulen = 0;
    syscall_set_stdout_cap((uint32_t)pid, ubuf, 4096u, &ulen);
    for (int t = 0; t < 400 && sched_is_pid_alive((uint32_t)pid); ++t)
        sched_sleep_ms(15);
    syscall_set_stdout_cap(0, NULL, 0, NULL);
    ubuf[ulen < 4096u ? ulen : 4095u] = '\0';
    if (ulen > 0) sh_puts(st, ubuf);
    kfree(ubuf);
}

static void run_sh_script(ShellState *st, const char *path) {
    const void *data = NULL;
    size_t sz = 0;
    if (vfs_read_file(path, &data, &sz) != 0 || !data) {
        char msg[160];
        ksnprintf(msg, sizeof(msg), "sh: script not found: %s\n", path);
        sh_puts(st, msg);
        return;
    }
    const char *src = (const char *)data;
    char ln[256];
    size_t pos = 0;
    while (pos < sz) {
        size_t n = 0;
        while (pos < sz && src[pos] != '\n' && src[pos] != '\r') {
            if (n + 1 < sizeof(ln)) ln[n++] = src[pos];
            pos++;
        }
        ln[n] = '\0';
        while (pos < sz && (src[pos] == '\n' || src[pos] == '\r')) pos++;
        const char *trim = ln;
        while (*trim == ' ' || *trim == '\t') trim++;
        if (trim[0] == '\0' || trim[0] == '#') continue;
        shell_exec(st, trim);
    }
}

static void cpuid_q(uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx) {
    uint32_t a, b, c, d;
    __asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d) : "a"(leaf), "c"(0));
    if (eax) *eax = a;
    if (ebx) *ebx = b;
    if (ecx) *ecx = c;
    if (edx) *edx = d;
}

static void build_path(const char *cwd, const char *arg, char *out, size_t out_cap) {
    if (!arg || arg[0] == '\0') {
        kstrncpy(out, cwd, out_cap);
        return;
    }

    char raw[256];
    if (arg[0] == '/') {
        kstrncpy(raw, arg, sizeof(raw));
    } else if (kstrcmp(cwd, "/") == 0) {
        ksnprintf(raw, sizeof(raw), "/%s", arg);
    } else {
        ksnprintf(raw, sizeof(raw), "%s/%s", cwd, arg);
    }

    /* Normalize '.' and '..' segments */
    char parts[16][32];
    int depth = 0;
    size_t i = 0;
    while (raw[i] != '\0') {
        while (raw[i] == '/') i++;
        if (raw[i] == '\0') break;
        char seg[32];
        size_t sl = 0;
        while (raw[i] != '\0' && raw[i] != '/') {
            if (sl + 1 < sizeof(seg)) seg[sl++] = raw[i];
            i++;
        }
        seg[sl] = '\0';

        if (kstrcmp(seg, ".") == 0) {
            continue;
        } else if (kstrcmp(seg, "..") == 0) {
            if (depth > 0) depth--;
        } else if (depth < 16) {
            kstrncpy(parts[depth++], seg, sizeof(parts[0]));
        }
    }

    if (depth == 0) {
        kstrncpy(out, "/", out_cap);
        return;
    }

    size_t pos = 0;
    for (int d = 0; d < depth; d++) {
        if (pos + 1 < out_cap) out[pos++] = '/';
        size_t len = kstrlen(parts[d]);
        for (size_t k = 0; k < len && pos + 1 < out_cap; k++) {
            out[pos++] = parts[d][k];
        }
    }
    out[pos] = '\0';
}

static const char *task_state_str(TaskState s) {
    switch (s) {
        case TASK_CREATED: return "CREATED";
        case TASK_READY: return "READY";
        case TASK_RUNNING: return "RUN";
        case TASK_BLOCKED: return "BLOCKED";
        case TASK_TERMINATING: return "TERM";
        case TASK_TERMINATED: return "TERM'D";
        default: return "UNUSED";
    }
}

static const char *skip_ws(const char *s) {
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void next_token(const char **p, char *buf, size_t cap) {
    const char *s = skip_ws(*p);
    size_t n = 0;
    while (*s != '\0' && *s != ' ' && *s != '\t') {
        if (n + 1 < cap) buf[n++] = *s;
        s++;
    }
    buf[n] = '\0';
    *p = s;
}

void shell_init(ShellState *st, ShellPrintFn print_fn, ShellOpenAppFn open_fn, void *ctx) {
    kstrncpy(st->cwd, "/", sizeof(st->cwd));
    st->print = print_fn;
    st->open_app = open_fn;
    st->ctx = ctx;
}

static void sh_disk_describe(ShellState *st) {
    static char d[2048];
    char line[200];
    fat32_internal_describe(d, sizeof(d));
    sh_puts(st, d);
    if (fat32v_is_mounted(0)) {
        ksnprintf(line, sizeof(line), "FAT32 unter %s, Schreiben %s\n", fat32_disk_volume() == 0 ? "/disk" : "/intern",
                  fat32v_writable(0) ? "erlaubt" : "gesperrt (disk unlock)");
        sh_puts(st, line);
    }
    if (fat32_disk_volume() > 0 && fat32_disk_volume() != FAT32_NONE) {
        ksnprintf(line, sizeof(line), "/disk ist der USB-Stick unter %s\n", usbvol_path(fat32_disk_volume() - 1));
        sh_puts(st, line);
    }
}

/* Erasing the built-in disk takes two steps: the first call shows what is on it and a number,
 * only the same command with this number within two minutes really does it. */
static int sh_erase_confirmed(ShellState *st, const char *what, const char *code) {
    static uint32_t want = 0;
    static uint64_t until = 0;
    static char want_what[24];
    char line[240];
    if (!ahci_is_ready() && !nvme_is_ready()) { sh_puts(st, "Keine interne Platte gefunden\n"); return 0; }
    uint32_t got = 0;
    for (const char *c = code; *c >= '0' && *c <= '9' && got < 100000; ++c) got = got * 10u + (uint32_t)(*c - '0');
    int ok = want != 0 && got == want && kstrcmp(what, want_what) == 0 && timer_uptime_ms() < until;
    want = 0;
    if (ok) return 1;
    if (code[0]) sh_puts(st, "Die Zahl stimmt nicht oder ist abgelaufen. Nichts wurde gelöscht.\n");
    sh_disk_describe(st);
    want = 1000u + (uint32_t)((timer_uptime_ms() * 2654435761ull >> 16) % 9000u);
    until = timer_uptime_ms() + 120000u;
    kstrncpy(want_what, what, sizeof(want_what));
    ksnprintf(line, sizeof(line), "ACHTUNG: ALLES auf dieser Platte wird gelöscht, auch Windows und eigene Dateien!\n"
              "Wirklich löschen? Dann innerhalb von 2 Minuten eingeben:  %s %u\n", what, want);
    serial_printf("[DISK] asked before erasing: %s %u\n", what, want);
    sh_puts(st, line);
    return 0;
}

static void shell_exec_single(ShellState *st, const char *cmdline) {
    if (!st || !cmdline) return;

    const char *p = cmdline;
    char cmd[32];
    next_token(&p, cmd, sizeof(cmd));
    if (cmd[0] == '\0') return;

    char line[256];

    if (kstrcmp(cmd, "help") == 0) {
        sh_puts(st,
            "MariniOS v1.2 Commands:\n"
            "  help / about      Help / System overview\n"
            "  ls/cd/pwd/cat     Browse VFS (/ramdisk, /home, /disk, /bin)\n"
            "  write/mkdir/rm    Edit files; sync saves to AHCI/NVMe disk\n"
            "  cp/mv/head/grep/wc/echo  File tools (supports |, >, >>)\n"
            "  sh <script.sh>    Execute shell script (.sh)\n"
            "  cc <src> [out]    Compile C source -> Ring-3 ELF64\n"
            "  run <elf>         Execute Ring-3 ELF64 binary (pipe-aware)\n"
            "  py [file | -c ..] Python 3 interpreter / REPL (pipe-aware)\n"
            "  snake/tetris/pong/breakout/ray3d  Launch Ring-3 Games\n"
            "  player [wav] / studio             Media Player & Audio Studio\n"
            "  writer/htmled/paint/viewer/calc   Desktop Productivity Apps\n"
            "  keymap [us|de] / clip [txt] Keyboard layout & system clipboard\n"
            "  fetch / hwcheck / selftest  System info, PC check & self-tests\n"
            "  disk [unlock|lock]          Built-in disk: show, allow or forbid writing\n"
            "  format fat32 / sync         Erase built-in disk (asks first) / save /home\n"
            "  install [format]            Install MariniOS on the built-in disk (asks first)\n"
            "  env / export K=V / cmd &    Environment vars & background tasks\n"
            "  ps / kill / forcekill / reap  Tasks / normal / forced / clear dead\n"
            "  crashes/crashtest Ring-3 crash log & live fault isolation test\n"
            "  cpuinfo / mem     SMP AP cores & PMM/Heap memory stats\n"
            "  ifconfig / dhcp   NIC (e1000/rtl8139) & DHCP lease\n"
            "  ping / nslookup   ICMP ping & DNS resolve\n"
            "  ntp / httpget     NTP clock & HTTP/1.0 download\n"
            "  httpd [start [p]|stop|status] Built-in HTTP/1.0 web server\n"
            "  browse [url]      Open Web Browser (http://, https://, file://)\n"
            "  gemini <prompt>   Ask Gemini AI (geminikey/geminiurl)\n"
            "  beep / chime      AC97 / PC-Speaker audio test\n"
            "  res [WxH]         Show or switch screen resolution live\n"
            "  usb [eject|mount] USB sticks: list, remove safely, mount again\n"
            "  open <app> [arg]  Open GUI (ide|browser|gemini|notes|crash|sysmon|hw)\n"
            "  reboot / poweroff Reboot or shut down PC\n");
    } else if (kstrcmp(cmd, "pwd") == 0) {
        ksnprintf(line, sizeof(line), "%s\n", st->cwd);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "ls") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        build_path(st->cwd, arg[0] ? arg : ".", path, sizeof(path));
        VfsItem *items = (VfsItem *)kmalloc(VFS_LIST_MAX * sizeof(VfsItem));
        int count = items ? vfs_list_copy(path, items, VFS_LIST_MAX) : -1;
        if (count < 0) {
            if (items) kfree(items);
            sh_puts(st, "ls: directory not found\n");
            return;
        }
        for (int i = 0; i < count; i++) {
            if (items[i].type == VFS_DIR) {
                ksnprintf(line, sizeof(line), "  [DIR]  %s/\n", items[i].name);
            } else {
                ksnprintf(line, sizeof(line), "  [FILE] %-18s (%llu B)\n",
                          items[i].name, (unsigned long long)items[i].size);
            }
            sh_puts(st, line);
        }
        kfree(items);
    } else if (kstrcmp(cmd, "cd") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            kstrncpy(st->cwd, "/", sizeof(st->cwd));
            return;
        }
        build_path(st->cwd, arg, path, sizeof(path));
        VfsType tp = VFS_FILE;
        if (vfs_stat(path, &tp, 0) != 0 || tp != VFS_DIR) {
            sh_puts(st, "cd: not a directory\n");
            return;
        }
        kstrncpy(st->cwd, path, sizeof(st->cwd));
    } else if (kstrcmp(cmd, "cat") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            sh_puts(st, "Usage: cat <file>\n");
            return;
        }
        build_path(st->cwd, arg, path, sizeof(path));
        const void *data = NULL;
        size_t size = 0;
        if (vfs_read_file(path, &data, &size) != 0) {
            sh_puts(st, "cat: file not found\n");
            return;
        }
        const uint8_t *bytes = (const uint8_t *)data;
        if (size >= 4 && bytes[0] == 0x7F && bytes[1] == 'E' && bytes[2] == 'L' && bytes[3] == 'F') {
            ksnprintf(line, sizeof(line), "<ELF64 binary: %llu bytes>\n", (unsigned long long)size);
            sh_puts(st, line);
            return;
        }
        char chunk[128];
        size_t pos = 0;
        while (pos < size) {
            size_t n = size - pos;
            if (n > sizeof(chunk) - 1) n = sizeof(chunk) - 1;
            kmemcpy(chunk, bytes + pos, n);
            chunk[n] = '\0';
            sh_puts(st, chunk);
            pos += n;
        }
        if (size == 0 || bytes[size - 1] != '\n') {
            sh_puts(st, "\n");
        }
    } else if (kstrcmp(cmd, "write") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        p = skip_ws(p);
        if (arg[0] == '\0') {
            sh_puts(st, "Usage: write <file> <text>\n");
            return;
        }
        build_path(st->cwd, arg, path, sizeof(path));
        if (vfs_write_file(path, p, kstrlen(p)) != 0) {
            sh_puts(st, "write: failed\n");
            return;
        }
        ksnprintf(line, sizeof(line), "Wrote %llu B -> %s\n",
                  (unsigned long long)kstrlen(p), path);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "mkdir") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            sh_puts(st, "Usage: mkdir <dir>\n");
            return;
        }
        build_path(st->cwd, arg, path, sizeof(path));
        if (!vfs_mkdir(path)) {
            sh_puts(st, "mkdir: failed\n");
            return;
        }
        ksnprintf(line, sizeof(line), "Created %s\n", path);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "rm") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            sh_puts(st, "Usage: rm <path>\n");
            return;
        }
        build_path(st->cwd, arg, path, sizeof(path));
        if (vfs_delete(path) != 0) {
            sh_puts(st, "rm: failed (missing or non-empty dir)\n");
        }
    } else if (kstrcmp(cmd, "pstest") == 0) {
        int pass = 0, fail = 0;
        uint32_t pid[5];
        for (int i = 0; i < 5; ++i) {
            int launched = elf_exec("/bin/counter.elf", "counter");
            pid[i] = launched > 0 ? (uint32_t)launched : 0;
            if (!pid[i]) ++fail;
            for (int j = 0; j < i && pid[i]; ++j)
                if (pid[j] == pid[i]) ++fail;
        }
        if (fail == 0) {
            ++pass;
            sh_puts(st, "[PTEST] five unique counter instances launched\n");
        } else {
            sh_puts(st, "[PTEST] FAIL unique counter instances\n");
        }

        if (pid[1] && sched_request_exit(pid[1]) == 0) {
            sched_sleep_ms(30);
            sched_reap_dead();
            if (!sched_is_pid_alive(pid[1])) {
                ++pass;
                sh_puts(st, "[PTEST] normal termination request completed\n");
            } else {
                ++fail;
                sh_puts(st, "[PTEST] FAIL normal termination request\n");
            }
        } else {
            ++fail;
            sh_puts(st, "[PTEST] FAIL normal termination request submission\n");
        }

        if (pid[2] && sched_force_kill(pid[2]) == 0 &&
            !sched_is_pid_alive(pid[2]) &&
            pid[0] && sched_is_pid_alive(pid[0]) &&
            pid[4] && sched_is_pid_alive(pid[4])) {
            ++pass;
            sh_puts(st, "[PTEST] one instance stopped; others remain alive\n");
        } else {
            ++fail;
            sh_puts(st, "[PTEST] FAIL isolated instance termination\n");
        }

        for (int i = 0; i < 5; ++i)
            if (pid[i] && sched_is_pid_alive(pid[i]))
                (void)sched_force_kill(pid[i]);
        sched_reap_dead();

        int protected_ok = sched_force_kill(0) < 0 && sched_force_kill(1) < 0;
        if (protected_ok) ++pass;
        else ++fail;

        int stress_fail = 0;
        for (int i = 0; i < 100; ++i) {
            int p = elf_exec("/bin/counter.elf", "counter-stress");
            if (p <= 0 || sched_force_kill((uint32_t)p) != 0) {
                stress_fail = 1;
                break;
            }
        }
        sched_reap_dead();
        if (!stress_fail) ++pass;
        else ++fail;
        ksnprintf(line, sizeof(line),
                  "[PTEST] complete pass=%d fail=%d protected=%s stress=%s\n",
                  pass, fail, protected_ok ? "ok" : "fail",
                  stress_fail ? "fail" : "100-cycle-ok");
        sh_puts(st, line);
        serial_printf("[PTEST] summary pass=%d fail=%d\n", pass, fail);
    } else if (kstrcmp(cmd, "ps") == 0) {
        Task tasks[16];
        int n = sched_snapshot(tasks, 16);
        sh_puts(st, "  PID  MODE   STATE   MEM(K)   CPU%  INST  NAME\n");
        for (int i = 0; i < n; i++) {
            uint64_t kb = tasks[i].mem_bytes / 1024ULL;
            int instances = 0;
            for (int j = 0; j < n; j++)
                if (kstrcmp(tasks[j].name, tasks[i].name) == 0)
                    ++instances;
            ksnprintf(line, sizeof(line), "  %-4u %-6s %-7s %-8llu %-5llu %-5d %s\n",
                      tasks[i].pid,
                      tasks[i].is_user ? "Ring3" : "Ring0",
                      task_state_str(tasks[i].state),
                      (unsigned long long)kb,
                      (unsigned long long)tasks[i].cpu_percent,
                      instances,
                      tasks[i].name);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "mem") == 0) {
        uint64_t total_mib = (pmm_total_pages() * PAGE_SIZE) / (1024ULL * 1024ULL);
        uint64_t used_mib = (pmm_used_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
        uint64_t free_mib = (pmm_free_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
        HeapStats hs;
        heap_get_stats(&hs);
        ksnprintf(line, sizeof(line),
                  "PMM : %llu MiB total | %llu MiB used | %llu MiB free\n"
                  "Heap: %llu KiB total | %llu KiB used | %llu KiB free (%llu allocs)\n",
                  (unsigned long long)total_mib,
                  (unsigned long long)used_mib,
                  (unsigned long long)free_mib,
                  (unsigned long long)(hs.total_bytes / 1024ULL),
                  (unsigned long long)(hs.used_bytes / 1024ULL),
                  (unsigned long long)(hs.free_bytes / 1024ULL),
                  (unsigned long long)hs.alloc_calls);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "uptime") == 0) {
        uint64_t ms = timer_uptime_ms();
        ksnprintf(line, sizeof(line), "Uptime: %llu.%02llu s (%llu ticks @ 100 Hz)\n",
                  (unsigned long long)(ms / 1000ULL),
                  (unsigned long long)((ms % 1000ULL) / 10ULL),
                  (unsigned long long)timer_ticks());
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "run") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            sh_puts(st, "Usage: run </bin/program.elf>\n");
            return;
        }
        if (arg[0] != '/' && kstrncmp(arg, "bin/", 4) != 0) {
            /* Try /bin/<arg> directly if unqualified, else resolve cwd */
            ksnprintf(path, sizeof(path), "/bin/%s", arg);
            if (!vfs_resolve(path)) {
                build_path(st->cwd, arg, path, sizeof(path));
            }
        } else {
            build_path(st->cwd, arg, path, sizeof(path));
        }
        const char *name = path;
        for (const char *q = path; *q; q++) {
            if (*q == '/') name = q + 1;
        }
        int pid = elf_exec(path, name);
        if (pid < 0) {
            ksnprintf(line, sizeof(line), "run: failed to launch %s\n", path);
            sh_puts(st, line);
        } else if (st->print == cap_print_fn) {
            exec_user_capture(st, pid);
        } else {
            ksnprintf(line, sizeof(line), "Spawned PID %d (%s) in Ring 3\n", pid, path);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "py") == 0 || kstrcmp(cmd, "python") == 0) {
        const char *rest = skip_ws(p);
        int pid = -1;
        if (rest[0] == '\0') {
            const char *av[1] = { "/bin/py.elf" };
            pid = elf_exec_args("/bin/py.elf", "py", 1, av);
            if (pid > 0) term_set_fg_pid((uint32_t)pid);
        } else if (kstrncmp(rest, "-c ", 3) == 0) {
            const char *code = skip_ws(rest + 3);
            /* Strip optional outer quotes */
            char code_buf[256];
            kstrncpy(code_buf, code, sizeof(code_buf));
            size_t cl = kstrlen(code_buf);
            if (cl >= 2 && ((code_buf[0] == '"' && code_buf[cl-1] == '"') ||
                            (code_buf[0] == '\'' && code_buf[cl-1] == '\''))) {
                code_buf[cl-1] = '\0';
                const char *av[3] = { "/bin/py.elf", "-c", code_buf + 1 };
                pid = elf_exec_args("/bin/py.elf", "py", 3, av);
            } else {
                const char *av[3] = { "/bin/py.elf", "-c", code_buf };
                pid = elf_exec_args("/bin/py.elf", "py", 3, av);
            }
            if (pid > 0 && st->print == cap_print_fn) exec_user_capture(st, pid);
        } else {
            char arg[128], path[128];
            next_token(&p, arg, sizeof(arg));
            build_path(st->cwd, arg, path, sizeof(path));
            const char *av[2] = { "/bin/py.elf", path };
            pid = elf_exec_args("/bin/py.elf", "py", 2, av);
            if (pid > 0) {
                if (st->print == cap_print_fn) exec_user_capture(st, pid);
                else if (!g_bg_exec) term_set_fg_pid((uint32_t)pid);
                else {
                    ksnprintf(line, sizeof(line), "[BG] Started py PID %d\n", pid);
                    sh_puts(st, line);
                }
            }
        }
        if (pid < 0) sh_puts(st, "py: failed to start /bin/py.elf\n");
    } else if (kstrcmp(cmd, "snake") == 0 || kstrcmp(cmd, "tetris") == 0 ||
               kstrcmp(cmd, "pong") == 0 || kstrcmp(cmd, "breakout") == 0) {
        char path[64];
        ksnprintf(path, sizeof(path), "/bin/%s.elf", cmd);
        int pid = elf_exec(path, cmd);
        if (pid < 0) {
            ksnprintf(line, sizeof(line), "%s: failed to launch %s\n", cmd, path);
        } else {
            ksnprintf(line, sizeof(line), "Launched %s (PID %d, Ring 3)\n", cmd, pid);
        }
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "player") == 0 || kstrcmp(cmd, "play") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        int pid = -1;
        if (arg[0]) {
            build_path(st->cwd, arg, path, sizeof(path));
            const char *av[2] = { "/bin/player.elf", path };
            pid = elf_exec_args("/bin/player.elf", "player", 2, av);
        } else {
            pid = elf_exec("/bin/player.elf", "player");
        }
        ksnprintf(line, sizeof(line), pid >= 0 ? "Launched Media Player (PID %d, Ring 3)\n" : "player: failed\n", pid);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "writer") == 0 || kstrcmp(cmd, "htmled") == 0 ||
               kstrcmp(cmd, "paint") == 0 || kstrcmp(cmd, "viewer") == 0) {
        const char *bin = "/bin/writer.elf";
        const char *nm  = "writer";
        if (kstrcmp(cmd, "htmled") == 0)      { bin = "/bin/htmled.elf"; nm = "htmled"; }
        else if (kstrcmp(cmd, "paint") == 0)  { bin = "/bin/paint.elf";  nm = "paint"; }
        else if (kstrcmp(cmd, "viewer") == 0) { bin = "/bin/viewer.elf"; nm = "viewer"; }
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        int pid = -1;
        if (arg[0]) {
            build_path(st->cwd, arg, path, sizeof(path));
            const char *av[2] = { bin, path };
            pid = elf_exec_args(bin, nm, 2, av);
        } else {
            pid = elf_exec(bin, nm);
        }
        if (pid >= 0) {
            ksnprintf(line, sizeof(line), "Launched %s (PID %d, Ring 3)\n", nm, pid);
        } else {
            ksnprintf(line, sizeof(line), "%s: failed\n", nm);
        }
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "calc") == 0 || kstrcmp(cmd, "ray3d") == 0 || kstrcmp(cmd, "studio") == 0) {
        const char *bin = "/bin/ray3d.elf";
        if (kstrcmp(cmd, "calc") == 0) bin = "/bin/calc.elf";
        else if (kstrcmp(cmd, "studio") == 0) bin = "/bin/studio.elf";
        int pid = elf_exec(bin, cmd);
        if (pid >= 0) ksnprintf(line, sizeof(line), "Launched %s (PID %d, Ring 3)\n", cmd, pid);
        else ksnprintf(line, sizeof(line), "%s: failed\n", cmd);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "sh") == 0) {
        char arg[128], path[128];
        next_token(&p, arg, sizeof(arg));
        if (!arg[0]) {
            sh_puts(st, "Usage: sh <script.sh>\n");
        } else {
            build_path(st->cwd, arg, path, sizeof(path));
            run_sh_script(st, path);
        }
    } else if (kstrcmp(cmd, "httpd") == 0) {
        char sub[16], arg2[16];
        next_token(&p, sub, sizeof(sub));
        next_token(&p, arg2, sizeof(arg2));
        if (kstrcmp(sub, "start") == 0) {
            uint16_t port = 8080;
            if (arg2[0]) {
                uint64_t v = 0;
                for (int k = 0; arg2[k] >= '0' && arg2[k] <= '9'; ++k)
                    v = v * 10u + (uint64_t)(arg2[k] - '0');
                if (v >= 1u && v <= 65535u) port = (uint16_t)v;
            }
            if (httpd_start(port) == 0) {
                char ip_s[24];
                uint32_t ip = 0;
                net_get_info(NULL, &ip, NULL, NULL, NULL, NULL);
                net_format_ipv4(ip, ip_s, sizeof(ip_s));
                ksnprintf(line, sizeof(line), "httpd running on http://%s:%u/ and http://127.0.0.1:%u/\n",
                          ip_s, (unsigned)port, (unsigned)port);
                sh_puts(st, line);
            } else {
                sh_puts(st, "httpd: failed to start\n");
            }
        } else if (kstrcmp(sub, "stop") == 0) {
            httpd_stop();
            sh_puts(st, "httpd stopped\n");
        } else {
            ksnprintf(line, sizeof(line), "httpd: %s (port=%u, requests=%llu)\n",
                      httpd_is_running() ? "running" : "stopped",
                      (unsigned)httpd_port(),
                      (unsigned long long)httpd_requests());
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "hwcheck") == 0) {
        uint32_t e1_c = 0, e1_d = 0, ext_d = 0;
        cpuid_q(1u, NULL, NULL, &e1_c, &e1_d);
        cpuid_q(0x80000001u, NULL, NULL, NULL, &ext_d);
        int has_fpu     = (e1_d & (1u << 0)) != 0;
        int has_apic    = (e1_d & (1u << 9)) != 0;
        int has_fxsr    = (e1_d & (1u << 24)) != 0;
        int has_sse     = (e1_d & (1u << 25)) != 0;
        int has_sse2    = (e1_d & (1u << 26)) != 0;
        int has_syscall = (ext_d & (1u << 11)) != 0;
        int has_nx      = (ext_d & (1u << 20)) != 0;
        int pass = 0, warn = 0;

        sh_puts(st, "MariniOS Hardware & Firmware Audit (hwcheck):\n");
        ksnprintf(line, sizeof(line), "  [CPU]  FPU=%s SSE=%s SSE2=%s FXSR=%s APIC=%s SYSCALL=%s NX=%s\n",
                  has_fpu ? "OK" : "NO", has_sse ? "OK" : "NO", has_sse2 ? "OK" : "NO",
                  has_fxsr ? "OK" : "NO", has_apic ? "OK" : "NO",
                  has_syscall ? "OK" : "NO", has_nx ? "OK" : "NO");
        sh_puts(st, line);
        if (has_sse2 && has_fxsr && has_nx) pass++; else warn++;

        ksnprintf(line, sizeof(line), "  [ABI]  SYSCALL/SYSRET MSR=%s | SMP Cores=%u/%u\n",
                  syscall_msr_enabled() ? "ACTIVE" : "OFF",
                  (unsigned)smp_online_count(), (unsigned)smp_cpu_count());
        sh_puts(st, line);
        if (syscall_msr_enabled()) pass++; else warn++;

        ksnprintf(line, sizeof(line), "  [DISK] AHCI=%s (%llu sec) | NVMe=%s (%llu sec) | USB-MSC=%s | FAT32=%s\n",
                  ahci_is_ready() ? ahci_model() : "none", (unsigned long long)ahci_sector_count(),
                  nvme_is_ready() ? nvme_model() : "none", (unsigned long long)nvme_sector_count(),
                  xhci_msc_is_ready() ? xhci_msc_model() : "none",
                  fat32_is_mounted() ? "MOUNTED" : "NONE");
        sh_puts(st, line);
        if (ahci_is_ready() || nvme_is_ready() || xhci_msc_is_ready()) pass++; else warn++;

        ksnprintf(line, sizeof(line), "  [BUS]  PCI=%d dev | USB xHCI=%s (HID=%d) | Display=%s | ACPI=%s\n",
                  pci_device_count(),
                  xhci_is_ready() ? "OK" : "none", xhci_hid_device_count(),
                  fb_can_resize() ? "VBE (BIOS)" : "GOP (UEFI)",
                  acpi_is_ready() ? acpi_oem_id() : "none");
        sh_puts(st, line);
        if (pci_device_count() > 0) pass++; else warn++;

        ksnprintf(line, sizeof(line), "  [IO]   NIC=%s (%s) | Audio=%s\n",
                  net_driver_name(), net_is_ready() ? "READY" : "OFF",
                  audio_driver_name());
        sh_puts(st, line);
        if (net_is_ready()) pass++; else warn++;

        ksnprintf(line, sizeof(line), "Result: %d core checks OK, %d optional warnings\n", pass, warn);
        sh_puts(st, line);
        serial_printf("[HWCHECK] pass=%d warn=%d ahci=%d nvme=%d usb=%d fat32=%d sysret=%d acpi=%d audio=%s\n",
                      pass, warn, ahci_is_ready(), nvme_is_ready(), xhci_msc_is_ready(),
                      fat32_is_mounted(), syscall_msr_enabled(), acpi_is_ready(), audio_driver_name());
    } else if (kstrcmp(cmd, "open") == 0) {
        char app[32], arg[128];
        next_token(&p, app, sizeof(app));
        next_token(&p, arg, sizeof(arg));
        if (app[0] == '\0') {
            sh_puts(st, "Usage: open <files|sysmon|notes> [file]\n");
            return;
        }
        if (st->open_app) {
            st->open_app(app, arg[0] ? arg : NULL, st->ctx);
        }
    } else if (kstrcmp(cmd, "clear") == 0) {
        if (st->open_app) {
            st->open_app("clear", NULL, st->ctx);
        }
    } else if (kstrcmp(cmd, "lspci") == 0) {
        int cnt = pci_device_count();
        ksnprintf(line, sizeof(line), "PCI Devices (%d):\n", cnt);
        sh_puts(st, line);
        for (int i = 0; i < cnt; i++) {
            const PciDevice *d = pci_get_device(i);
            ksnprintf(line, sizeof(line), "  %02x:%02x.%u %04x:%04x %-8s %s\n",
                      d->bus, d->slot, d->func, d->vendor_id, d->device_id,
                      pci_vendor_name(d->vendor_id),
                      pci_class_name(d->class_code, d->subclass, d->prog_if));
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "res") == 0 || kstrcmp(cmd, "resolution") == 0) {
        char arg1[32], arg2[16];
        next_token(&p, arg1, sizeof(arg1));
        next_token(&p, arg2, sizeof(arg2));
        if (arg1[0] == '\0') {
            uint64_t fw = 0, fh = 0;
            fb_get_info(&fw, &fh, 0, 0);
            ksnprintf(line, sizeof(line),
                      "Display: %llux%llux32 (Live resize: %s)\n"
                      "Usage  : res <WxH> (e.g. res 800x600 | 1024x768 | 1280x720 | 1280x800 | 1600x900 | 1920x1080)\n",
                      (unsigned long long)fw, (unsigned long long)fh,
                      fb_can_resize() ? "Bochs VBE ready" : "boot/limine.conf only");
            sh_puts(st, line);
            return;
        }
        uint32_t nw = 0, nh = 0;
        const char *q = arg1;
        while (*q >= '0' && *q <= '9') { nw = nw * 10u + (uint32_t)(*q - '0'); ++q; }
        if (*q == 'x' || *q == 'X') {
            ++q;
            while (*q >= '0' && *q <= '9') { nh = nh * 10u + (uint32_t)(*q - '0'); ++q; }
        } else if (arg2[0]) {
            const char *q2 = arg2;
            while (*q2 >= '0' && *q2 <= '9') { nh = nh * 10u + (uint32_t)(*q2 - '0'); ++q2; }
        }
        int rc = fb_set_mode(nw, nh, 1);
        if (rc == 0) {
            OsConfig cfg; cfg_load(&cfg);
            cfg.disp_w = nw; cfg.disp_h = nh;
            (void)cfg_save(&cfg);
            ksnprintf(line, sizeof(line), "Resolution switched to %ux%ux32\n", nw, nh);
            sh_puts(st, line);
        } else if (rc == -3) {
            sh_puts(st, "res: live switch requires Bochs/QEMU VBE; edit boot/limine.conf for UEFI/real HW\n");
        } else {
            ksnprintf(line, sizeof(line), "res: invalid mode %ux%u (allowed: 640..1920 width%8==0, 480..1200)\n", nw, nh);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "ramstatus") == 0) {
        uint64_t total_mib = (pmm_total_pages() * PAGE_SIZE) / (1024ULL * 1024ULL);
        uint64_t free_mib  = (pmm_free_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL);
        ksnprintf(line, sizeof(line),
                  "Mode   : 100%% Live-RAM Resident (USB/ISO safe to remove)\n"
                  "RAMDisk: %d file(s), %llu B mounted at /ramdisk\n"
                  "Memory : %llu MiB free / %llu MiB total\n",
                  tar_ramdisk_files(), (unsigned long long)tar_ramdisk_bytes(),
                  (unsigned long long)free_mib, (unsigned long long)total_mib);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "cpuinfo") == 0 || kstrcmp(cmd, "smp") == 0) {
        ksnprintf(line, sizeof(line), "SMP: %u / %u CPU(s) online | LAPIC=0x%llx (%s)\n",
                  smp_online_count(), smp_cpu_count(),
                  (unsigned long long)smp_lapic_base(),
                  smp_lapic_enabled() ? "ON" : "OFF");
        sh_puts(st, line);
        for (uint32_t i = 0; i < smp_cpu_count(); i++) {
            const CpuCoreInfo *c = smp_get_core(i);
            if (!c) continue;
            ksnprintf(line, sizeof(line), "  CPU#%u APIC=%u [%s] online=%d heartbeats=%llu\n",
                      c->cpu_index, c->lapic_id, c->is_bsp ? "BSP" : "AP ",
                      c->online, (unsigned long long)c->heartbeats);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "diskinfo") == 0 || kstrcmp(cmd, "disk") == 0) {
        char sub[16];
        next_token(&p, sub, sizeof(sub));
        if (kstrcmp(sub, "unlock") == 0) {
            int rc = fat32_internal_unlock();
            sh_puts(st, rc == 0 ? "Interne Platte: Schreiben ist erlaubt, bis zum Ausschalten oder 'disk lock'\n"
                      : rc == -2 ? "Das ist die Startpartition des Rechners. Sie bleibt gesperrt, sonst startet er vielleicht nicht mehr.\n"
                                 : "Auf der internen Platte ist keine FAT32-Partition, die beschrieben werden könnte.\n");
        } else if (kstrcmp(sub, "lock") == 0) {
            fat32_internal_lock();
            sh_puts(st, "Interne Platte: schreibgeschützt\n");
        } else if (sub[0]) {
            sh_puts(st, "disk | disk unlock | disk lock\n");
        } else {
            sh_disk_describe(st);
        }
    } else if (kstrcmp(cmd, "format") == 0) {
        char arg[32], code[16];
        next_token(&p, arg, sizeof(arg));
        next_token(&p, code, sizeof(code));
        if (kstrcmp(arg, "fat32") != 0) {
            sh_puts(st, "format fat32: löscht die ganze interne Platte und richtet sie für MariniOS ein (fragt vorher nach)\n");
        } else if (sh_erase_confirmed(st, "format fat32", code)) {
            sh_puts(st, fat32_format_disk("AI-OS DISK ") == 0 ? "format: fertig, die Platte ist jetzt /disk\n"
                                                              : "format: fehlgeschlagen (Platte unter 35 MB oder Schreibfehler)\n");
        }
    } else if (kstrcmp(cmd, "sync") == 0) {
        if (!ahci_is_ready()) {
            sh_puts(st, "sync: keine SATA-Platte. Zum Behalten: Menü Sichern\n");
        } else if (ahci_vfs_sync() == 0) {
            if (fat32_is_mounted())
                sh_puts(st, "sync: persisted /home/* to FAT32 /disk/home\n");
            else
                sh_puts(st, "sync: persisted /home/* to SATA AHCI disk (LBA 2048)\n");
        } else {
            sh_puts(st, "sync: nicht gesichert, die interne Platte gehört nicht MariniOS oder ist schreibgeschützt (disk). Zum Behalten: Menü Sichern\n");
        }
    } else if (kstrcmp(cmd, "usb") == 0) {
        char sub[16], which[16];
        next_token(&p, sub, sizeof(sub));
        next_token(&p, which, sizeof(which));
        int only = -1;
        for (int i = 0; i < XHCI_MAX_MSC; ++i)
            if (kstrcmp(which, usbvol_path(i)) == 0 || kstrcmp(which, usbvol_path(i) + 1) == 0) only = i;
        int done = 0;
        for (int i = 0; i < XHCI_MAX_MSC; ++i) {
            if (which[0] && only != i) continue;
            if (kstrcmp(sub, "eject") == 0) {
                if (!usbvol_mounted(i)) continue;
                int rc = usbvol_eject(i);
                ksnprintf(line, sizeof(line), rc == 0 ? "%s: ausgeworfen, der Stick kann abgezogen werden\n"
                                                      : "%s: Schreibfehler beim Auswerfen, Daten bitte prüfen\n", usbvol_path(i));
                sh_puts(st, line);
                done = 1;
            } else if (kstrcmp(sub, "mount") == 0) {
                if (usbvol_remount(i) == 0) { sh_puts(st, "usb: wird eingebunden\n"); done = 1; }
            } else if (xhci_msc_present(i)) {
                done = 1;
                if (!usbvol_mounted(i)) {
                    ksnprintf(line, sizeof(line), "%s: '%s' angesteckt, nicht eingebunden\n", usbvol_path(i), xhci_msc_name(i));
                } else {
                    char lbl[16];
                    uint64_t tot = 0;
                    fat32v_get_info(i + 1, lbl, sizeof(lbl), &tot, 0, 0, 0);
                    ksnprintf(line, sizeof(line), "%s: '%s' FAT32 '%s', %llu MB, frei %llu MB\n", usbvol_path(i), xhci_msc_name(i),
                              lbl, (unsigned long long)(tot / 1024u), (unsigned long long)(fat32v_free_kib(i + 1) / 1024u));
                }
                sh_puts(st, line);
            }
        }
        if (!done) sh_puts(st, "usb: kein passender USB-Stick (usb | usb eject [usb] | usb mount)\n");
    } else if (kstrcmp(cmd, "usbinfo") == 0) {
        ksnprintf(line, sizeof(line),
                  "xHCI USB 3.0: %s | HID=%d (kbd=%s, mouse=%s) events=%llu\n",
                  xhci_is_ready() ? "READY" : "NONE",
                  xhci_hid_device_count(),
                  xhci_has_keyboard() ? "yes" : "no",
                  xhci_has_mouse() ? "yes" : "no",
                  (unsigned long long)xhci_event_count());
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "ifconfig") == 0) {
        if (!net_is_ready()) {
            sh_puts(st, "NIC: no e1000 or RTL8139 device ready\n");
        } else {
            uint8_t mac[6];
            uint32_t ip = 0, gw = 0, dns = 0;
            uint64_t tx = 0, rx = 0;
            char ip_s[24], gw_s[24], dns_s[24];
            net_get_info(mac, &ip, &gw, &dns, &tx, &rx);
            net_format_ipv4(ip, ip_s, sizeof(ip_s));
            net_format_ipv4(gw, gw_s, sizeof(gw_s));
            net_format_ipv4(dns, dns_s, sizeof(dns_s));
            ksnprintf(line, sizeof(line),
                      "eth0 (%s, %s): MAC=%02x:%02x:%02x:%02x:%02x:%02x\n"
                      "  IP=%s/24  GW=%s  DNS=%s  TX=%llu  RX=%llu\n",
                      net_driver_name(),
                      net_dhcp_bound() ? "DHCP" : "Static",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                      ip_s, gw_s, dns_s,
                      (unsigned long long)tx, (unsigned long long)rx);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "netdiag") == 0) {
        NetDiagStats nd;
        net_get_diag(&nd);
        ksnprintf(line, sizeof(line),
                  "Network Diagnostics:\n"
                  "  TCP retransmits : %llu\n"
                  "  IP bad checksum : %llu\n"
                  "  DNS queries/fail: %llu / %llu\n"
                  "  FW allow / drop : %llu / %llu\n",
                  (unsigned long long)nd.tcp_retransmits,
                  (unsigned long long)nd.ip_bad_csum,
                  (unsigned long long)nd.dns_queries,
                  (unsigned long long)nd.dns_failures,
                  (unsigned long long)nd.fw_allowed,
                  (unsigned long long)nd.fw_dropped);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "fw") == 0) {
        char sub[16], arg1[24], arg2[16];
        next_token(&p, sub, sizeof(sub));
        next_token(&p, arg1, sizeof(arg1));
        next_token(&p, arg2, sizeof(arg2));
        if (kstrcmp(sub, "clear") == 0) {
            net_fw_clear();
            sh_puts(st, "Firewall rules cleared.\n");
        } else if ((kstrcmp(sub, "drop") == 0 || kstrcmp(sub, "allow") == 0) && arg1[0]) {
            uint8_t proto = 0;
            if (kstrcmp(arg1, "icmp") == 0) proto = 1;
            else if (kstrcmp(arg1, "tcp") == 0) proto = 6;
            else if (kstrcmp(arg1, "udp") == 0) proto = 17;
            uint32_t dport32 = 0;
            for (int i = 0; arg2[i] >= '0' && arg2[i] <= '9'; ++i)
                dport32 = dport32 * 10u + (uint32_t)(arg2[i] - '0');
            uint16_t dport = (dport32 <= 65535u) ? (uint16_t)dport32 : 0;
            uint8_t act = (kstrcmp(sub, "drop") == 0) ? NET_FW_ACTION_DROP : NET_FW_ACTION_ALLOW;
            int id = net_fw_add_rule(proto, 0, 0, dport, act);
            if (id >= 0) {
                ksnprintf(line, sizeof(line), "Firewall rule #%d added: %s %s port=%u\n",
                          id, sub, arg1, (unsigned)dport);
                sh_puts(st, line);
            } else {
                sh_puts(st, "Firewall rule table full.\n");
            }
        } else {
            sh_puts(st, "Usage: fw <allow|drop> <any|icmp|tcp|udp> [dport] | fw clear\n");
        }
    } else if (kstrcmp(cmd, "dhcp") == 0) {
        if (!net_is_ready()) {
            sh_puts(st, "dhcp: no NIC ready\n");
            return;
        }
        sh_puts(st, "Requesting DHCP lease...\n");
        if (net_dhcp_renew() == 0) {
            uint32_t ip = 0, gw = 0, dns = 0;
            char ips[24], gws[24], dnss[24];
            net_get_info(0, &ip, &gw, &dns, 0, 0);
            net_format_ipv4(ip, ips, sizeof(ips));
            net_format_ipv4(gw, gws, sizeof(gws));
            net_format_ipv4(dns, dnss, sizeof(dnss));
            ksnprintf(line, sizeof(line), "DHCP bound: IP=%s GW=%s DNS=%s\n", ips, gws, dnss);
            sh_puts(st, line);
        } else {
            sh_puts(st, "DHCP timeout (kept fallback IP)\n");
        }
    } else if (kstrcmp(cmd, "nslookup") == 0) {
        char host[96];
        next_token(&p, host, sizeof(host));
        if (host[0] == '\0') {
            sh_puts(st, "Usage: nslookup <hostname>\n");
            return;
        }
        uint32_t ip = 0;
        if (net_dns_resolve(host, &ip) == 0) {
            char ips[24];
            net_format_ipv4(ip, ips, sizeof(ips));
            ksnprintf(line, sizeof(line), "%s -> %s\n", host, ips);
            sh_puts(st, line);
        } else {
            sh_puts(st, "nslookup: failed / timeout\n");
        }
    } else if (kstrcmp(cmd, "ntp") == 0 || kstrcmp(cmd, "date") == 0) {
        char arg[64];
        next_token(&p, arg, sizeof(arg));
        uint32_t srv = 0;
        if (arg[0]) (void)net_dns_resolve(arg, &srv);
        if (kstrcmp(cmd, "ntp") == 0 || net_get_utc_time(0, 0, 0, 0, 0, 0) != 0) {
            if (net_ntp_sync(srv) != 0) {
                sh_puts(st, "ntp: sync failed / timeout\n");
                return;
            }
        }
        uint32_t y, m, d, hh, mm, ss;
        if (net_get_utc_time(&y, &m, &d, &hh, &mm, &ss) == 0) {
            ksnprintf(line, sizeof(line), "UTC Time: %04u-%02u-%02u %02u:%02u:%02u UTC\n",
                      y, m, d, hh, mm, ss);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "httpget") == 0) {
        char url[160], out_arg[128];
        next_token(&p, url, sizeof(url));
        next_token(&p, out_arg, sizeof(out_arg));
        if (url[0] == '\0') {
            sh_puts(st, "Usage: httpget <http://host[:port]/path> [vfs_file]\n");
            return;
        }
        static char http_body[4096];
        size_t blen = 0;
        int code = net_http_get(url, http_body, sizeof(http_body), &blen);
        if (code < 0) {
            ksnprintf(line, sizeof(line), "httpget: failed: %s (err=%d)\n", net_http_strerror(code), code);
            sh_puts(st, line);
            return;
        }
        ksnprintf(line, sizeof(line), "HTTP %d (%llu bytes)\n", code, (unsigned long long)blen);
        sh_puts(st, line);
        if (out_arg[0]) {
            char vpath[128];
            build_path(st->cwd, out_arg, vpath, sizeof(vpath));
            if (vfs_write_file(vpath, http_body, blen) == 0) {
                ksnprintf(line, sizeof(line), "Saved -> %s\n", vpath);
                sh_puts(st, line);
            }
        } else {
            size_t show = (blen > 512) ? 512 : blen;
            http_body[show] = '\0';
            sh_puts(st, http_body);
            if (show == 0 || http_body[show - 1] != '\n')
                sh_puts(st, "\n");
        }
    } else if (kstrcmp(cmd, "ping") == 0) {
        if (!net_is_ready()) {
            sh_puts(st, "ping: network interface not ready\n");
            return;
        }
        char arg[96];
        next_token(&p, arg, sizeof(arg));
        uint32_t dst = 0x0A000202u; /* 10.0.2.2 */
        if (arg[0] && net_dns_resolve(arg, &dst) != 0) {
            ksnprintf(line, sizeof(line), "ping: cannot resolve '%s'\n", arg);
            sh_puts(st, line);
            return;
        }
        char ip_s[24];
        net_format_ipv4(dst, ip_s, sizeof(ip_s));
        ksnprintf(line, sizeof(line), "PING %s (32 bytes):\n", ip_s);
        sh_puts(st, line);
        for (int seq = 1; seq <= 3; seq++) {
            uint64_t rtt = 0;
            uint8_t ttl = 0;
            int rc = net_ping(dst, 1200, &rtt, &ttl);
            if (rc == 0) {
                ksnprintf(line, sizeof(line), "  Reply from %s: seq=%d ttl=%u time=%llu ms\n",
                          ip_s, seq, (unsigned)ttl, (unsigned long long)rtt);
            } else {
                ksnprintf(line, sizeof(line), "  Request timed out (seq=%d, rc=%d)\n", seq, rc);
            }
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "cc") == 0) {
        char src_arg[128], out_arg[128], src_path[128], out_path[128];
        next_token(&p, src_arg, sizeof(src_arg));
        next_token(&p, out_arg, sizeof(out_arg));
        if (src_arg[0] == '\0') {
            sh_puts(st, "Usage: cc <source.c> [out.elf]\n");
            return;
        }
        build_path(st->cwd, src_arg, src_path, sizeof(src_path));
        if (out_arg[0]) {
            build_path(st->cwd, out_arg, out_path, sizeof(out_path));
        } else {
            kstrncpy(out_path, src_path, sizeof(out_path));
            size_t l = kstrlen(out_path);
            if (l >= 2 && out_path[l - 2] == '.' && out_path[l - 1] == 'c')
                out_path[l - 2] = '\0';
            ksnprintf(line, sizeof(line), "%s.elf", out_path);
            kstrncpy(out_path, line, sizeof(out_path));
        }
        char diag[160];
        (void)cc_compile_file(src_path, out_path, diag, sizeof(diag));
        sh_puts(st, diag);
        sh_puts(st, "\n");
    } else if (kstrcmp(cmd, "browse") == 0 || kstrcmp(cmd, "browser") == 0) {
        char url[256];
        next_token(&p, url, sizeof(url));
        if (st->open_app)
            st->open_app("browser", url[0] ? url : NULL, st->ctx);
    } else if (kstrcmp(cmd, "geminikey") == 0) {
        char key[128];
        next_token(&p, key, sizeof(key));
        if (key[0] == '\0') {
            sh_puts(st, "Usage: geminikey <AIza...>\n");
            return;
        }
        gemini_set_api_key(key);
        sh_puts(st, "Gemini API key configured in RAM.\n");
    } else if (kstrcmp(cmd, "geminiurl") == 0) {
        char url[160];
        next_token(&p, url, sizeof(url));
        if (url[0] == '\0') {
            ksnprintf(line, sizeof(line), "Gemini endpoint: %s\n", gemini_get_endpoint());
            sh_puts(st, line);
            return;
        }
        gemini_set_endpoint(url);
        ksnprintf(line, sizeof(line), "Gemini endpoint -> %s\n", gemini_get_endpoint());
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "gemini") == 0) {
        const char *prompt = skip_ws(p);
        if (!prompt || prompt[0] == '\0') {
            if (st->open_app) st->open_app("gemini", NULL, st->ctx);
            return;
        }
        static char rep[1024];
        int code = gemini_ask(prompt, 0, rep, sizeof(rep));
        ksnprintf(line, sizeof(line), "[Gemini HTTP %d]\n%s\n", code, rep);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "kill") == 0) {
        char arg[24];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] < '0' || arg[0] > '9') {
            sh_puts(st, "Usage: kill <pid>\n");
            return;
        }
        uint32_t pid = 0;
        for (int i = 0; arg[i] >= '0' && arg[i] <= '9'; i++) {
            pid = pid * 10u + (uint32_t)(arg[i] - '0');
        }
        int rc = sched_request_exit(pid);
        if (rc == 0) {
            ksnprintf(line, sizeof(line), "Termination requested for PID %u\n", pid);
            sh_puts(st, line);
        } else {
            ksnprintf(line, sizeof(line), "kill: cannot terminate PID %u (protected or missing)\n", pid);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "forcekill") == 0) {
        char arg[24];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] < '0' || arg[0] > '9') {
            sh_puts(st, "Usage: forcekill <pid>\n");
            return;
        }
        uint32_t pid = 0;
        for (int i = 0; arg[i] >= '0' && arg[i] <= '9'; i++)
            pid = pid * 10u + (uint32_t)(arg[i] - '0');
        int rc = sched_force_kill(pid);
        ksnprintf(line, sizeof(line), rc == 0 ? "Force-terminated PID %u\n" : "forcekill: cannot terminate PID %u (protected or missing)\n", pid);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "reap") == 0) {
        sched_reap_dead();
        sh_puts(st, "Reaped dead task slots and freed kernel stacks\n");
    } else if (kstrcmp(cmd, "prio") == 0) {
        char a1[24], a2[16];
        next_token(&p, a1, sizeof(a1));
        next_token(&p, a2, sizeof(a2));
        if (a1[0] < '0' || a1[0] > '9' || a2[0] < '0' || a2[0] > '3') {
            sh_puts(st, "Usage: prio <pid> <0..3>\n");
            return;
        }
        uint32_t pid = 0;
        for (int i = 0; a1[i] >= '0' && a1[i] <= '9'; i++)
            pid = pid * 10u + (uint32_t)(a1[i] - '0');
        uint8_t pr = (uint8_t)(a2[0] - '0');
        if (sched_set_priority(pid, pr) == 0) {
            ksnprintf(line, sizeof(line), "Set PID %u priority to %u\n", pid, (unsigned)pr);
            sh_puts(st, line);
        } else {
            ksnprintf(line, sizeof(line), "prio: PID %u not found\n", pid);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "crashes") == 0) {
        char arg[32];
        next_token(&p, arg, sizeof(arg));
        if (kstrcmp(arg, "clear") == 0) {
            crash_clear();
            sh_puts(st, "Crash log cleared\n");
            return;
        }
        if (kstrcmp(arg, "save") == 0) {
            if (crash_save_report("/home/crash_report.txt") == 0) {
                sh_puts(st, "Saved /home/crash_report.txt\n");
            } else {
                sh_puts(st, "crashes save: failed\n");
            }
            return;
        }
        int n = crash_count();
        if (n == 0) {
            sh_puts(st, "No Ring-3 crashes recorded.\n");
            return;
        }
        sh_puts(st, "  ID   PID  VEC  EXCEPTION             RIP                TASK\n");
        for (int i = 0; i < n; i++) {
            const CrashRecord *r = crash_get(i);
            if (!r) continue;
            ksnprintf(line, sizeof(line), "  %-4u %-4u #%-2u  %-21s 0x%014llx %s\n",
                      r->id, r->pid, (unsigned)r->vector,
                      r->exc_name, (unsigned long long)r->rip, r->task_name);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "crashtest") == 0) {
        char arg[24];
        next_token(&p, arg, sizeof(arg));
        int kind = 0;
        if (kstrcmp(arg, "div0") == 0 || kstrcmp(arg, "de") == 0) {
            kind = 1;
        } else if (kstrcmp(arg, "ud") == 0 || kstrcmp(arg, "ud2") == 0) {
            kind = 2;
        } else if (arg[0] != '\0' && kstrcmp(arg, "pf") != 0) {
            sh_puts(st, "Usage: crashtest <pf|div0|ud>\n");
            return;
        }
        int pid = crash_trigger_test(kind);
        if (pid < 0) {
            sh_puts(st, "crashtest: failed to spawn Ring-3 fault task\n");
        } else {
            ksnprintf(line, sizeof(line),
                      "Spawned isolated Ring-3 test PID %d (type '%s') -> check 'crashes'\n",
                      pid, kind == 1 ? "div0" : (kind == 2 ? "ud2" : "pf"));
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "beep") == 0 || kstrcmp(cmd, "sound") == 0) {
        audio_play_tone(587, 100);
        ksnprintf(line, sizeof(line), "Audio played (%s)\n",
                  audio_has_ac97() ? "AC97 PCM DMA" : "PC Speaker");
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "chime") == 0) {
        audio_play_chime();
        ksnprintf(line, sizeof(line), "Startup chime played (%s)\n",
                  audio_has_ac97() ? "AC97 PCM DMA" : "PC Speaker");
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "reboot") == 0) {
        sh_puts(st, "Rebooting...\n");
        sys_reboot();
    } else if (kstrcmp(cmd, "poweroff") == 0 || kstrcmp(cmd, "shutdown") == 0) {
        sh_puts(st, "Shutting down...\n");
        sys_shutdown();
    } else if (kstrcmp(cmd, "echo") == 0) {
        const char *txt = skip_ws(p);
        if (txt && txt[0]) {
            sh_puts(st, txt);
        }
        sh_puts(st, "\n");
    } else if (kstrcmp(cmd, "cp") == 0) {
        char src_arg[96], dst_arg[96], src[128], dst[128];
        next_token(&p, src_arg, sizeof(src_arg));
        next_token(&p, dst_arg, sizeof(dst_arg));
        if (!src_arg[0] || !dst_arg[0]) {
            sh_puts(st, "Usage: cp <src> <dst>\n");
            return;
        }
        build_path(st->cwd, src_arg, src, sizeof(src));
        build_path(st->cwd, dst_arg, dst, sizeof(dst));
        const void *data = NULL;
        size_t sz = 0;
        if (vfs_read_file(src, &data, &sz) != 0) {
            ksnprintf(line, sizeof(line), "cp: cannot read '%s'\n", src);
            sh_puts(st, line);
            return;
        }
        if (vfs_write_file(dst, data, (uint32_t)sz) != 0) {
            ksnprintf(line, sizeof(line), "cp: cannot write '%s'\n", dst);
            sh_puts(st, line);
            return;
        }
        ksnprintf(line, sizeof(line), "Copied %u bytes: %s -> %s\n", (unsigned)sz, src, dst);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "mv") == 0) {
        char src_arg[96], dst_arg[96], src[128], dst[128];
        next_token(&p, src_arg, sizeof(src_arg));
        next_token(&p, dst_arg, sizeof(dst_arg));
        if (!src_arg[0] || !dst_arg[0]) {
            sh_puts(st, "Usage: mv <src> <dst>\n");
            return;
        }
        build_path(st->cwd, src_arg, src, sizeof(src));
        build_path(st->cwd, dst_arg, dst, sizeof(dst));
        const void *data = NULL;
        size_t sz = 0;
        if (vfs_read_file(src, &data, &sz) != 0) {
            ksnprintf(line, sizeof(line), "mv: cannot read '%s'\n", src);
            sh_puts(st, line);
            return;
        }
        if (vfs_write_file(dst, data, (uint32_t)sz) != 0) {
            ksnprintf(line, sizeof(line), "mv: cannot write '%s'\n", dst);
            sh_puts(st, line);
            return;
        }
        vfs_delete(src);
        ksnprintf(line, sizeof(line), "Moved %u bytes: %s -> %s\n", (unsigned)sz, src, dst);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "head") == 0) {
        char a1[96], a2[16], path[128];
        next_token(&p, a1, sizeof(a1));
        next_token(&p, a2, sizeof(a2));
        const char *data = NULL;
        size_t sz = 0;
        int max_lines = 10;
        if (g_pipe_in && (!a1[0] || (a1[0] >= '1' && a1[0] <= '9' && !a2[0]))) {
            data = g_pipe_in;
            sz = g_pipe_in_len;
            if (a1[0] >= '1' && a1[0] <= '9') {
                int val = 0;
                for (int i = 0; a1[i] >= '0' && a1[i] <= '9'; i++) val = val * 10 + (a1[i] - '0');
                if (val > 0) max_lines = val;
            }
        } else {
            if (!a1[0]) {
                sh_puts(st, "Usage: head <file> [lines]\n");
                return;
            }
            if (a2[0] >= '1' && a2[0] <= '9') {
                int val = 0;
                for (int i = 0; a2[i] >= '0' && a2[i] <= '9'; i++) val = val * 10 + (a2[i] - '0');
                if (val > 0) max_lines = val;
            }
            build_path(st->cwd, a1, path, sizeof(path));
            const void *raw = NULL;
            if (vfs_read_file(path, &raw, &sz) != 0 || !raw) {
                ksnprintf(line, sizeof(line), "head: cannot read '%s'\n", path);
                sh_puts(st, line);
                return;
            }
            data = (const char *)raw;
        }
        int lines_printed = 0;
        size_t i = 0;
        while (i < sz && lines_printed < max_lines) {
            size_t start = i;
            while (i < sz && data[i] != '\n') i++;
            size_t len = i - start;
            char seg[128];
            size_t pos = 0;
            while (pos < len) {
                size_t chunk = len - pos;
                if (chunk > sizeof(seg) - 1) chunk = sizeof(seg) - 1;
                kmemcpy(seg, data + start + pos, chunk);
                seg[chunk] = '\0';
                sh_puts(st, seg);
                pos += chunk;
            }
            sh_puts(st, "\n");
            lines_printed++;
            if (i < sz && data[i] == '\n') i++;
        }
    } else if (kstrcmp(cmd, "grep") == 0) {
        char pat[64], path_arg[96], path[128];
        next_token(&p, pat, sizeof(pat));
        next_token(&p, path_arg, sizeof(path_arg));
        if (!pat[0] || (!path_arg[0] && !g_pipe_in)) {
            sh_puts(st, "Usage: grep <pattern> [file]\n");
            return;
        }
        const char *data = NULL;
        size_t sz = 0;
        if (!path_arg[0] && g_pipe_in) {
            data = g_pipe_in;
            sz = g_pipe_in_len;
        } else {
            build_path(st->cwd, path_arg, path, sizeof(path));
            const void *raw = NULL;
            if (vfs_read_file(path, &raw, &sz) != 0 || !raw) {
                ksnprintf(line, sizeof(line), "grep: cannot read '%s'\n", path);
                sh_puts(st, line);
                return;
            }
            data = (const char *)raw;
        }
        size_t plen = kstrlen(pat);
        size_t i = 0;
        uint32_t lineno = 1;
        int matches = 0;
        while (i < sz) {
            size_t start = i;
            while (i < sz && data[i] != '\n') i++;
            size_t len = i - start;
            int found = 0;
            if (len >= plen) {
                for (size_t k = 0; k + plen <= len; k++) {
                    if (kmemcmp(data + start + k, pat, plen) == 0) {
                        found = 1;
                        break;
                    }
                }
            }
            if (found) {
                matches++;
                ksnprintf(line, sizeof(line), "%u: ", (unsigned)lineno);
                sh_puts(st, line);
                char seg[128];
                size_t pos = 0;
                while (pos < len) {
                    size_t chunk = len - pos;
                    if (chunk > sizeof(seg) - 1) chunk = sizeof(seg) - 1;
                    kmemcpy(seg, data + start + pos, chunk);
                    seg[chunk] = '\0';
                    sh_puts(st, seg);
                    pos += chunk;
                }
                sh_puts(st, "\n");
            }
            lineno++;
            if (i < sz && data[i] == '\n') i++;
        }
        if (matches == 0) {
            sh_puts(st, "(no matches)\n");
        }
    } else if (kstrcmp(cmd, "wc") == 0) {
        char path_arg[96], path[128];
        next_token(&p, path_arg, sizeof(path_arg));
        const char *data = NULL;
        size_t sz = 0;
        if (!path_arg[0] && g_pipe_in) {
            data = g_pipe_in;
            sz = g_pipe_in_len;
        } else if (path_arg[0]) {
            build_path(st->cwd, path_arg, path, sizeof(path));
            const void *raw = NULL;
            if (vfs_read_file(path, &raw, &sz) != 0 || !raw) {
                ksnprintf(line, sizeof(line), "wc: cannot read '%s'\n", path);
                sh_puts(st, line);
                return;
            }
            data = (const char *)raw;
        } else {
            sh_puts(st, "Usage: wc <file>  (or pipe input)\n");
            return;
        }
        uint32_t nl = 0, words = 0;
        int in_w = 0;
        for (size_t i = 0; i < sz; ++i) {
            if (data[i] == '\n') nl++;
            if (data[i] == ' ' || data[i] == '\n' || data[i] == '\t' || data[i] == '\r') {
                in_w = 0;
            } else if (!in_w) {
                in_w = 1;
                words++;
            }
        }
        ksnprintf(line, sizeof(line), "  %u lines, %u words, %llu bytes\n",
                  (unsigned)nl, (unsigned)words, (unsigned long long)sz);
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "fetch") == 0) {
        uint64_t w = 0, h = 0;
        fb_get_info(&w, &h, 0, 0);
        uint64_t total_mb = (pmm_total_pages() * 4ULL) / 1024ULL;
        uint64_t used_mb = (pmm_used_pages_count() * 4ULL) / 1024ULL;
        uint64_t free_mb = (pmm_free_pages_count() * 4ULL) / 1024ULL;
        sh_puts(st,
            "    /\\      MariniOS v1.2 x86-64 (Markus + Gemini // Prism Glass)\n"
            "   /  \\     -----------------------------------------------------\n");
        ksnprintf(line, sizeof(line), "  / /\\ \\    CPUs:    %u / %u cores online | SYSCALL/SYSRET: %s\n",
                  (unsigned)smp_online_count(), (unsigned)smp_cpu_count(),
                  syscall_msr_enabled() ? "ON" : "OFF");
        sh_puts(st, line);
        ksnprintf(line, sizeof(line), " / ____ \\   Display: %llux%llux32 (%s)\n",
                  (unsigned long long)w, (unsigned long long)h, fb_can_resize() ? "Bochs VBE" : "UEFI GOP");
        sh_puts(st, line);
        ksnprintf(line, sizeof(line), "/_/    \\_\\  Memory:  %llu / %llu MiB (%llu MiB free)\n",
                  (unsigned long long)used_mb, (unsigned long long)total_mb, (unsigned long long)free_mb);
        sh_puts(st, line);
        const char *stor = "RAM VFS only";
        if (fat32_is_mounted()) stor = nvme_is_ready() && !ahci_is_ready() ? "NVMe PCIe FAT32 (/disk)" : "AHCI/NVMe FAT32 (/disk)";
        ksnprintf(line, sizeof(line), "            Storage: %s\n", stor);
        sh_puts(st, line);
        ksnprintf(line, sizeof(line), "            Network: %s (%s)\n",
                  net_driver_name(), net_is_ready() ? "ready" : "offline");
        sh_puts(st, line);
        ksnprintf(line, sizeof(line), "            Audio:   %s\n",
                  audio_has_ac97() ? "AC97 PCM DMA" : "PC Speaker");
        sh_puts(st, line);
        ksnprintf(line, sizeof(line), "            Input:   Keymap %s | Clipboard %u B\n",
                  ps2_keymap_name(), (unsigned)clip_len());
        sh_puts(st, line);
    } else if (kstrcmp(cmd, "keymap") == 0) {
        char arg[16];
        next_token(&p, arg, sizeof(arg));
        if (arg[0] == '\0') {
            ksnprintf(line, sizeof(line), "Keyboard layout: %s (use 'keymap us' or 'keymap de')\n", ps2_keymap_name());
            sh_puts(st, line);
        } else if (kstrcmp(arg, "de") == 0 || kstrcmp(arg, "DE") == 0 || kstrcmp(arg, "qwertz") == 0) {
            ps2_set_keymap(KEYMAP_DE);
            { OsConfig cfg; cfg_load(&cfg); cfg.keymap_id = 1; (void)cfg_save(&cfg); }
            sh_puts(st, "Keyboard layout switched to DE (QWERTZ)\n");
            serial_printf("[INPUT] Keymap switched to DE\n");
        } else if (kstrcmp(arg, "us") == 0 || kstrcmp(arg, "US") == 0 || kstrcmp(arg, "qwerty") == 0) {
            ps2_set_keymap(KEYMAP_US);
            { OsConfig cfg; cfg_load(&cfg); cfg.keymap_id = 0; (void)cfg_save(&cfg); }
            sh_puts(st, "Keyboard layout switched to US (QWERTY)\n");
            serial_printf("[INPUT] Keymap switched to US\n");
        } else {
            sh_puts(st, "Usage: keymap <us|de>\n");
        }
    } else if (kstrcmp(cmd, "clip") == 0) {
        const char *txt = skip_ws(p);
        if (!txt || txt[0] == '\0') {
            static char cbuf[512];
            int n = clip_get(cbuf, sizeof(cbuf));
            if (n == 0) {
                sh_puts(st, "Clipboard is empty (Ctrl+C to copy, Ctrl+V to paste)\n");
            } else {
                ksnprintf(line, sizeof(line), "Clipboard (%u B): %s\n", (unsigned)clip_len(), cbuf);
                sh_puts(st, line);
            }
        } else if (kstrcmp(txt, "clear") == 0) {
            clip_clear();
            sh_puts(st, "Clipboard cleared\n");
        } else {
            int n = clip_set(txt, kstrlen(txt));
            ksnprintf(line, sizeof(line), "Clipboard set (%d B)\n", n);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "selftest") == 0) {
        int pass = 0, fail = 0;
        sh_puts(st, "Running MariniOS kernel self-tests...\n");
        serial_printf("[SELFTEST] starting\n");

        /* 1. Heap + 64-bit kmemset/kmemcpy unaligned check */
        uint8_t *buf = (uint8_t *)kmalloc(512);
        if (buf) {
            kmemset(buf, 0xA5, 512);
            kmemset(buf + 3, 0x5A, 251);
            kmemcpy(buf + 261, buf + 3, 251);
            int ok = 1;
            for (int k = 0; k < 251; k++) {
                if (buf[261 + k] != 0x5A) { ok = 0; break; }
            }
            if (buf[0] != 0xA5 || buf[2] != 0xA5 || buf[254] != 0xA5) ok = 0;
            kfree(buf);
            if (ok) {
                pass++;
                sh_puts(st, "  [PASS] Heap + 64-bit kmemset/kmemcpy\n");
                serial_printf("[SELFTEST] PASS heap+kstring\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] Heap + 64-bit kmemset/kmemcpy\n");
                serial_printf("[SELFTEST] FAIL heap+kstring\n");
            }
        } else {
            fail++;
            sh_puts(st, "  [FAIL] kmalloc(512) returned NULL\n");
            serial_printf("[SELFTEST] FAIL kmalloc\n");
        }

        /* 2. SMP AP bringup check */
        if (smp_online_count() == smp_cpu_count() && smp_online_count() >= 1) {
            pass++;
            ksnprintf(line, sizeof(line), "  [PASS] SMP %u/%u cores online\n",
                      (unsigned)smp_online_count(), (unsigned)smp_cpu_count());
            sh_puts(st, line);
            serial_printf("[SELFTEST] PASS smp %u/%u\n",
                          (unsigned)smp_online_count(), (unsigned)smp_cpu_count());
        } else {
            fail++;
            sh_puts(st, "  [FAIL] SMP core count mismatch\n");
            serial_printf("[SELFTEST] FAIL smp\n");
        }

        /* 3. VFS + FAT32 R/W cache roundtrip */
        const char *test_path = fat32_is_mounted() ? "/disk/.st_rw" : "/tmp/.st_rw";
        const char *payload = "AI-OS-SELFTEST-OK-2026";
        const void *rdata = NULL;
        size_t rsz = 0;
        int fs_ok = (vfs_write_file(test_path, payload, (uint32_t)kstrlen(payload)) == 0 &&
                     vfs_read_file(test_path, &rdata, &rsz) == 0 &&
                     rdata != NULL &&
                     rsz == kstrlen(payload) &&
                     kmemcmp(rdata, payload, rsz) == 0 &&
                     vfs_delete(test_path) == 0);
        if (fs_ok) {
            pass++;
            ksnprintf(line, sizeof(line), "  [PASS] VFS/FAT32 R/W roundtrip (%s)\n", test_path);
            sh_puts(st, line);
            serial_printf("[SELFTEST] PASS vfs_rw %s\n", test_path);
        } else {
            fail++;
            sh_puts(st, "  [FAIL] VFS/FAT32 R/W roundtrip\n");
            serial_printf("[SELFTEST] FAIL vfs_rw\n");
        }

        /* 3b. System clipboard roundtrip */
        {
            char cbuf[32];
            int wn = clip_set("CLIP_OK_42", 10);
            int rn = clip_get(cbuf, sizeof(cbuf));
            if (wn == 10 && rn == 10 && kstrcmp(cbuf, "CLIP_OK_42") == 0) {
                pass++;
                sh_puts(st, "  [PASS] System Clipboard roundtrip\n");
                serial_printf("[SELFTEST] PASS clipboard\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] System Clipboard roundtrip\n");
                serial_printf("[SELFTEST] FAIL clipboard\n");
            }
            clip_clear();
        }

        /* 3c. Shell pipe & redirect check */
        {
            const char *pp = fat32_is_mounted() ? "/disk/.st_pipe" : "/tmp/.st_pipe";
            char cmd_p[96];
            ksnprintf(cmd_p, sizeof(cmd_p), "echo PIPE_OK | grep PIPE > %s", pp);
            shell_exec(st, cmd_p);
            const void *pdata = NULL;
            size_t psz = 0;
            int pok = (vfs_read_file(pp, &pdata, &psz) == 0 && pdata && psz >= 7 && kmemcmp(pdata, "1: PIPE_OK", 10) == 0);
            (void)vfs_delete(pp);
            if (pok) {
                pass++;
                sh_puts(st, "  [PASS] Shell pipe + redirect (| >)\n");
                serial_printf("[SELFTEST] PASS pipe_redir\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] Shell pipe + redirect (| >)\n");
                serial_printf("[SELFTEST] FAIL pipe_redir\n");
            }
        }

        /* 3d. SYSCALL/SYSRET MSR check */
        if (syscall_msr_enabled()) {
            pass++;
            sh_puts(st, "  [PASS] SYSCALL/SYSRET MSRs enabled\n");
            serial_printf("[SELFTEST] PASS syscall_msr\n");
        } else {
            fail++;
            sh_puts(st, "  [FAIL] SYSCALL/SYSRET MSRs disabled\n");
            serial_printf("[SELFTEST] FAIL syscall_msr\n");
        }

        /* 3e. Shell script execution check */
        {
            const char *sp = fat32_is_mounted() ? "/disk/.st_sh" : "/tmp/.st_sh";
            char cmd_s[96];
            ksnprintf(cmd_s, sizeof(cmd_s), "sh /home/demo.sh > %s", sp);
            shell_exec(st, cmd_s);
            const void *sdata = NULL;
            size_t ssz = 0;
            int sok = (vfs_read_file(sp, &sdata, &ssz) == 0 && sdata && ssz >= 9u && kmemcmp(sdata, "[demo.sh]", 9) == 0);
            (void)vfs_delete(sp);
            if (sok) {
                pass++;
                sh_puts(st, "  [PASS] Shell script (.sh) execution\n");
                serial_printf("[SELFTEST] PASS sh_script\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] Shell script (.sh) execution\n");
                serial_printf("[SELFTEST] FAIL sh_script\n");
            }
        }

        /* 3f. PNG/zlib decoder & FAT32 subdirectory + LFN check */
        {
            const void *pdata = NULL;
            size_t psz = 0;
            uint32_t pw = 0, ph = 0, *pargb = NULL;
            int png_ok = (vfs_read_file("/home/badge.png", &pdata, &psz) == 0 && pdata &&
                          png_decode((const uint8_t *)pdata, psz, &pw, &ph, &pargb) == 0 &&
                          pw == 64u && ph == 48u && pargb != NULL);
            if (pargb) kfree(pargb);
            if (png_ok) {
                pass++;
                sh_puts(st, "  [PASS] PNG/zlib decoder (/home/badge.png 64x48)\n");
                serial_printf("[SELFTEST] PASS png_decode 64x48\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] PNG/zlib decoder\n");
                serial_printf("[SELFTEST] FAIL png_decode\n");
            }
        }

        /* 3g. C-Compiler native compilation check */
        {
            char cdiag[96];
            int cc_ok = (cc_compile_file("/home/gui_demo.c", "/tmp/.st_gui.elf", cdiag, sizeof(cdiag)) == 0);
            (void)vfs_delete("/tmp/.st_gui.elf");
            if (cc_ok) {
                pass++;
                sh_puts(st, "  [PASS] Native C compiler GUI app (/home/gui_demo.c)\n");
                serial_printf("[SELFTEST] PASS cc_gui\n");
            } else {
                fail++;
                sh_puts(st, "  [FAIL] Native C compiler GUI app\n");
                serial_printf("[SELFTEST] FAIL cc_gui: %s\n", cdiag);
            }
        }

        /* 4. Ring-3 ELF64 exec check */
        int pid = elf_exec("/bin/hello.elf", "selftest-hello");
        if (pid > 0) {
            for (int t = 0; t < 100 && sched_is_pid_alive((uint32_t)pid); t++) {
                sched_sleep_ms(20);
            }
            pass++;
            ksnprintf(line, sizeof(line), "  [PASS] Ring-3 ELF64 exec (PID %d)\n", pid);
            sh_puts(st, line);
            serial_printf("[SELFTEST] PASS elf_exec pid=%d\n", pid);
        } else {
            fail++;
            sh_puts(st, "  [FAIL] Ring-3 ELF64 exec /bin/hello.elf\n");
            serial_printf("[SELFTEST] FAIL elf_exec\n");
        }

        ksnprintf(line, sizeof(line), "Selftest complete: %d passed, %d failed\n", pass, fail);
        sh_puts(st, line);
        serial_printf("[SELFTEST] summary pass=%d fail=%d\n", pass, fail);
    } else if (kstrcmp(cmd, "env") == 0) {
        for (int i = 0; i < g_env_cnt; ++i) {
            ksnprintf(line, sizeof(line), "%s=%s\n", g_env[i].key, g_env[i].val);
            sh_puts(st, line);
        }
    } else if (kstrcmp(cmd, "export") == 0) {
        const char *kv = skip_ws(p);
        const char *eq = 0;
        for (const char *q = kv; *q; ++q) { if (*q == '=') { eq = q; break; } }
        if (!eq || eq == kv) {
            sh_puts(st, "Usage: export KEY=VALUE\n");
        } else {
            char kbuf[24];
            size_t kl = (size_t)(eq - kv);
            if (kl >= sizeof(kbuf)) kl = sizeof(kbuf) - 1;
            kmemcpy(kbuf, kv, kl);
            kbuf[kl] = '\0';
            env_set(kbuf, eq + 1);
        }
    } else if (kstrcmp(cmd, "install") == 0) {
        char arg[16], code[16];
        next_token(&p, arg, sizeof(arg));
        next_token(&p, code, sizeof(code));
        if (kstrcmp(arg, "format") == 0) {
            if (!sh_erase_confirmed(st, "install format", code)) return;
            sh_puts(st, "Die Platte wird eingerichtet ...\n");
            if (fat32_format_disk("MARINIOS") != 0) {
                sh_puts(st, "install: Einrichten fehlgeschlagen (Platte unter 35 MB oder Schreibfehler)\n");
                return;
            }
        } else if (fat32_disk_volume() != 0) { /* a foreign disk or none; never onto a stick */
            sh_puts(st, "install: keine von MariniOS eingerichtete interne Platte.\n"
                        "'install format' löscht die ganze interne Platte und installiert dort (fragt vorher nach).\n");
            return;
        }
        if (!fat32v_writable(0)) {
            sh_puts(st, "install: die interne Platte ist schreibgeschützt ('disk unlock')\n");
            return;
        }
        const void *kimg = NULL, *initrd = NULL;
        size_t ksz = 0, isz = 0;
        if (kernel_live_image(&kimg, &ksz) != 0 || !kimg) {
            sh_puts(st, "install: live kernel image unavailable\n");
            return;
        }
        (void)vfs_mkdir("/disk/EFI");
        (void)vfs_mkdir("/disk/EFI/BOOT");
        (void)vfs_mkdir("/disk/boot");
        (void)vfs_mkdir("/disk/boot/limine");
        (void)vfs_mkdir("/disk/home");

        int ok = 1;
        if (embedded_bootx64_efi_size > 0) {
            if (vfs_write_file("/disk/EFI/BOOT/BOOTX64.EFI", embedded_bootx64_efi, (size_t)embedded_bootx64_efi_size) != 0)
                ok = 0;
        }
        if (vfs_write_file("/disk/boot/kernel.elf", kimg, ksz) != 0) ok = 0;
        if (kernel_live_initrd(&initrd, &isz) == 0 && initrd) {
            if (vfs_write_file("/disk/boot/initrd.tar", initrd, isz) != 0) ok = 0;
        }
        const char *lconf =
            "timeout: 2\n\n"
            "/MariniOS v1.2 (Installed on Disk)\n"
            "protocol: limine\n"
            "path: boot():/boot/kernel.elf\n"
            "module_path: boot():/boot/initrd.tar\n"
            "resolution: 1280x800x32\n";
        if (vfs_write_file("/disk/boot/limine/limine.conf", lconf, kstrlen(lconf)) != 0) ok = 0;
        const char *inst_txt = "MariniOS v1.2 installed cleanly onto /disk (UEFI + Limine)!\n";
        (void)vfs_write_file("/disk/home/installed.txt", inst_txt, kstrlen(inst_txt));

        if (ok) {
            ksnprintf(line, sizeof(line),
                      "Installed bootable MariniOS to /disk (kernel %llu KiB + BOOTX64.EFI + initrd + limine.conf)\n",
                      (unsigned long long)(ksz / 1024ULL));
            sh_puts(st, line);
            serial_printf("[INSTALL] OK kernel=%llu uefi=%llu\n",
                          (unsigned long long)ksz, (unsigned long long)embedded_bootx64_efi_size);
        } else {
            sh_puts(st, "install: partial write error on /disk\n");
            serial_printf("[INSTALL] FAIL\n");
        }
    } else if (kstrcmp(cmd, "about") == 0) {
        sh_puts(st,
            "MariniOS v1.2 (Markus + Gemini x86-64 OS + C-Compiler + IDE + Browser + Audio Studio)\n"
            "Features: SMP LAPIC, 2M VMM (W^X/NX), SYSCALL/SYSRET, AHCI+NVMe, USB3 xHCI,\n"
            "          e1000/RTL8139, DHCP/DNS/NTP/TCP, TLS 1.2/1.3, HTTPD, AC97,\n"
            "          C-Compiler, C-IDE, MariniWeb, Task Manager, Crash Manager, GUI\n");
    } else {
        size_t cl = kstrlen(cmd);
        char binp[96];
        ksnprintf(binp, sizeof(binp), "/bin/%s.elf", cmd);
        if (cl >= 4 && kstrcmp(cmd + cl - 3, ".sh") == 0) {
            char spath[128];
            build_path(st->cwd, cmd, spath, sizeof(spath));
            run_sh_script(st, spath);
        } else if (vfs_resolve(binp)) {
            int pid = elf_exec(binp, cmd);
            ksnprintf(line, sizeof(line), pid >= 0 ? "Launched %s (PID %d)\n" : "Failed %s\n", binp, pid);
            sh_puts(st, line);
        } else {
            ksnprintf(line, sizeof(line), "Unknown command: '%s' (type 'help')\n", cmd);
            sh_puts(st, line);
        }
    }
}

void shell_exec(ShellState *st, const char *cmdline) {
    if (!st || !cmdline) return;

    char copy[256];
    expand_env_vars(cmdline, copy, sizeof(copy));

    /* Check trailing background '&' */
    g_bg_exec = 0;
    size_t clen = kstrlen(copy);
    while (clen > 0 && (copy[clen - 1] == ' ' || copy[clen - 1] == '\t')) copy[--clen] = '\0';
    if (clen > 0 && copy[clen - 1] == '&') {
        g_bg_exec = 1;
        copy[--clen] = '\0';
        while (clen > 0 && (copy[clen - 1] == ' ' || copy[clen - 1] == '\t')) copy[--clen] = '\0';
    }

    /* Parse optional single pipe '|' and output redirect '>' or '>>' outside quotes */
    char *pipe_rhs = NULL;
    char *redir_file = NULL;
    int redir_append = 0;
    int in_sq = 0, in_dq = 0;
    for (int i = 0; copy[i]; ++i) {
        char c = copy[i];
        if (c == '\'' && !in_dq) in_sq = !in_sq;
        else if (c == '"' && !in_sq) in_dq = !in_dq;
        else if (!in_sq && !in_dq) {
            if (c == '|' && !pipe_rhs && !redir_file) {
                copy[i] = '\0';
                pipe_rhs = &copy[i + 1];
            } else if (c == '>' && !redir_file) {
                copy[i] = '\0';
                if (copy[i + 1] == '>') {
                    redir_append = 1;
                    copy[i + 1] = '\0';
                    redir_file = &copy[i + 2];
                } else {
                    redir_file = &copy[i + 1];
                }
                break;
            }
        }
    }

    if (!pipe_rhs && !redir_file) {
        shell_exec_single(st, copy);
        return;
    }

    ShellCap cap = { (char *)kmalloc(8192), 0, 8192 };
    if (!cap.buf) {
        shell_exec_single(st, copy);
        return;
    }
    cap.buf[0] = '\0';

    ShellPrintFn orig_print = st->print;
    void *orig_ctx = st->ctx;

    if (pipe_rhs) {
        st->print = cap_print_fn;
        st->ctx = &cap;
        shell_exec_single(st, copy);
        st->print = orig_print;
        st->ctx = orig_ctx;

        g_pipe_in = cap.buf;
        g_pipe_in_len = cap.len;

        if (redir_file) {
            ShellCap cap2 = { (char *)kmalloc(8192), 0, 8192 };
            if (cap2.buf) {
                cap2.buf[0] = '\0';
                st->print = cap_print_fn;
                st->ctx = &cap2;
                shell_exec_single(st, pipe_rhs);
                st->print = orig_print;
                st->ctx = orig_ctx;
                kfree(cap.buf);
                cap = cap2;
            } else {
                shell_exec_single(st, pipe_rhs);
            }
        } else {
            shell_exec_single(st, pipe_rhs);
        }
        g_pipe_in = NULL;
        g_pipe_in_len = 0;
    } else {
        st->print = cap_print_fn;
        st->ctx = &cap;
        shell_exec_single(st, copy);
        st->print = orig_print;
        st->ctx = orig_ctx;
    }

    if (redir_file) {
        char farg[128], out_path[128];
        const char *rp = redir_file;
        next_token(&rp, farg, sizeof(farg));
        if (!farg[0]) {
            sh_puts(st, "redirect: missing filename\n");
        } else {
            build_path(st->cwd, farg, out_path, sizeof(out_path));
            int rc = -1;
            if (redir_append) {
                const void *old_data = NULL;
                size_t old_sz = 0;
                if (vfs_read_file(out_path, &old_data, &old_sz) == 0 && old_data && old_sz > 0) {
                    char *comb = (char *)kmalloc(old_sz + cap.len + 1);
                    if (comb) {
                        kmemcpy(comb, old_data, old_sz);
                        if (cap.len > 0) kmemcpy(comb + old_sz, cap.buf, cap.len);
                        rc = vfs_write_file(out_path, comb, old_sz + cap.len);
                        kfree(comb);
                    }
                } else {
                    rc = vfs_write_file(out_path, cap.buf, cap.len);
                }
            } else {
                rc = vfs_write_file(out_path, cap.buf, cap.len);
            }
            if (rc != 0) {
                char msg[160];
                ksnprintf(msg, sizeof(msg), "redirect: failed writing '%s'\n", out_path);
                sh_puts(st, msg);
            }
        }
    }

    kfree(cap.buf);
    g_bg_exec = 0;
}
