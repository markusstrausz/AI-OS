#define LIMINE_API_REVISION 3
#include <limine.h>
#include <stdint.h>
#include <stddef.h>

#include "cpu/acpi.h"
#include "cpu/fpu.h"
#include "cpu/gdt.h"
#include "cpu/idt.h"
#include "cpu/pic.h"
#include "cpu/smp.h"
#include "drivers/ahci.h"
#include "drivers/nvme.h"
#include "drivers/audio.h"
#include "drivers/fb.h"
#include "drivers/pci.h"
#include "drivers/ps2.h"
#include "drivers/serial.h"
#include "drivers/timer.h"
#include "drivers/xhci.h"
#include "fs/fat32.h"
#include "fs/usbvol.h"
#include "fs/tar.h"
#include "fs/vfs.h"
#include "gui/gui.h"
#include "lib/kstring.h"
#include "lib/panic.h"
#include "mm/heap.h"
#include "mm/pmm.h"
#include "mm/vmm.h"
#include "net/stream.h"
#include "net/net.h"
#include "proc/elf.h"
#include "proc/syscall.h"
#include "sched/sched.h"
#include "shell/console.h"

__attribute__((used, section(".limine_requests_start")))
static volatile LIMINE_REQUESTS_START_MARKER;

__attribute__((used, section(".limine_requests")))
static volatile LIMINE_BASE_REVISION(3);

__attribute__((used, section(".limine_requests")))
static volatile struct limine_framebuffer_request framebuffer_request = {
    .id = LIMINE_FRAMEBUFFER_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_memmap_request memmap_request = {
    .id = LIMINE_MEMMAP_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_hhdm_request hhdm_request = {
    .id = LIMINE_HHDM_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_address_request kaddr_request = {
    .id = LIMINE_EXECUTABLE_ADDRESS_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_bootloader_info_request bootloader_request = {
    .id = LIMINE_BOOTLOADER_INFO_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_stack_size_request stack_request = {
    .id = LIMINE_STACK_SIZE_REQUEST,
    .revision = 0,
    .stack_size = 65536
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_module_request module_request = {
    .id = LIMINE_MODULE_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_mp_request mp_request = {
    .id = LIMINE_MP_REQUEST,
    .revision = 0,
    .flags = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_rsdp_request rsdp_request = {
    .id = LIMINE_RSDP_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_file_request exec_file_request = {
    .id = LIMINE_EXECUTABLE_FILE_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests")))
static volatile struct limine_executable_cmdline_request cmdline_request = {
    .id = LIMINE_EXECUTABLE_CMDLINE_REQUEST,
    .revision = 0
};

__attribute__((used, section(".limine_requests_end")))
static volatile LIMINE_REQUESTS_END_MARKER;

int kernel_live_image(const void **data_out, size_t *size_out)
{
    if (!exec_file_request.response || !exec_file_request.response->executable_file)
        return -1;
    const struct limine_file *f = exec_file_request.response->executable_file;
    if (!f->address || f->size == 0)
        return -1;
    if (data_out) *data_out = f->address;
    if (size_out) *size_out = (size_t)f->size;
    return 0;
}

int kernel_live_initrd(const void **data_out, size_t *size_out)
{
    if (!module_request.response || module_request.response->module_count == 0)
        return -1;
    const struct limine_file *m = module_request.response->modules[0];
    if (!m || !m->address || m->size == 0)
        return -1;
    if (data_out) *data_out = m->address;
    if (size_out) *size_out = (size_t)m->size;
    return 0;
}

static void cpuid_call(uint32_t leaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(0));
}

static void read_cpu_info(char *vendor_out, char *brand_out)
{
    uint32_t eax, ebx, ecx, edx;
    cpuid_call(0, &eax, &ebx, &ecx, &edx);
    ((uint32_t *)vendor_out)[0] = ebx;
    ((uint32_t *)vendor_out)[1] = edx;
    ((uint32_t *)vendor_out)[2] = ecx;
    vendor_out[12] = '\0';

    cpuid_call(0x80000000u, &eax, &ebx, &ecx, &edx);
    if (eax >= 0x80000004u) {
        uint32_t *p = (uint32_t *)brand_out;
        cpuid_call(0x80000002u, &p[0], &p[1], &p[2], &p[3]);
        cpuid_call(0x80000003u, &p[4], &p[5], &p[6], &p[7]);
        cpuid_call(0x80000004u, &p[8], &p[9], &p[10], &p[11]);
        brand_out[48] = '\0';
    } else {
        ksnprintf(brand_out, 49, "x86-64 Generic CPU");
    }
}

static void klog(uint32_t fg, const char *fmt, ...)
{
    char buf[512];
    va_list args;
    va_start(args, fmt);
    kvsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    serial_puts(buf);
    if (fb_ready()) {
        fb_set_color(fg, 0xFF0B1220);
        fb_puts(buf);
    }
}

/* A disk that MariniOS formatted becomes /disk. Every other one belongs to another system
 * (often Windows): it appears as /intern and stays write-protected. */
static void mount_internal(const char *bus)
{
    if (fat32v_mount(0) != 0) return;
    char lbl[16];
    uint64_t kib = 0;
    int ours = fat32_internal_is_ours();
    fat32v_get_info(0, lbl, sizeof(lbl), &kib, 0, 0, 0);
    if (ours) fat32_use_as_disk(0);
    else (void)vfs_mkdir("/intern");
    klog(0xFF4ADE80, "[FS  ] FAT32 on %s ('%s', %llu MiB) at %s\n", bus, lbl, (unsigned long long)(kib / 1024u),
         ours ? "/disk" : "/intern, read-only");
}

/* The stick that the boot loader took the kernel from */
static void find_boot_stick(void)
{
    if (!exec_file_request.response || !exec_file_request.response->executable_file) return;
    const struct limine_file *f = exec_file_request.response->executable_file;
    serial_printf("[BOOT] Loaded from media type %u, partition %u, disk id %x\n", f->media_type, f->partition_index, f->mbr_disk_id);
    if (f->media_type != LIMINE_MEDIA_TYPE_GENERIC) return; /* CD or network */
    int found = -1, many = 0;
    for (int i = 0; i < XHCI_MAX_MSC; ++i) {
        int dir = 0;
        size_t size = 0;
        if (!usbvol_mounted(i) || fat32v_stat(i + 1, "/boot/kernel.elf", &dir, &size) != 0 || size != f->size) continue;
        /* Limine often reports 0 here; then the kernel file alone has to do */
        if (f->mbr_disk_id && f->mbr_disk_id != fat32v_disk_id(i + 1)) continue;
        if (found < 0) found = i;
        ++many;
    }
    if (found < 0) return;
    if (many > 1) serial_puts("[USB ] Several sticks look like the boot stick, taking the first\n");
    fat32_set_boot_volume(found + 1);
    serial_printf("[USB ] Started from the stick at %s\n", usbvol_path(found));
}

static void worker_hb_task(void *arg)
{
    (void)arg;
    for (;;) {
        sched_sleep_ms(500);
        stream_reap();
    }
}

void kmain(void)
{
    serial_init();
    serial_puts("\n========================================\n");
    serial_puts("MariniOS v1.2 (x86-64 SMP + USB + AHCI/NVMe + Net + Audio)\n");
    serial_puts("========================================\n");

    if (!LIMINE_BASE_REVISION_SUPPORTED)
        kernel_panic("Limine base revision not supported");
    if (!memmap_request.response || !hhdm_request.response || !kaddr_request.response)
        kernel_panic("Missing required Limine boot responses");

    int console_only = cmdline_request.response && cmdline_request.response->cmdline &&
                       kstrcmp(cmdline_request.response->cmdline, "console") == 0;
    uint64_t fbw = 1280, fbh = 800;
    if (framebuffer_request.response && framebuffer_request.response->framebuffer_count > 0) {
        fb_init(framebuffer_request.response->framebuffers[0]);
        fb_get_info(&fbw, &fbh, 0, 0);
    }

    if (fb_ready()) {
        fb_fill_rect(0, 0, (uint32_t)fbw, 48, 0xFF162B4D);
        fb_fill_rect(0, 48, (uint32_t)fbw, 2, 0xFF38BDF8);
        fb_set_color(0xFF7DD3FC, 0xFF162B4D);
        fb_puts(" MariniOS v1.2  |  x86-64 SMP + xHCI USB + AHCI/NVMe + Net + Audio + GUI");
        fb_set_color(0xFFE6EDF3, 0xFF0B1220);
        fb_puts("\n\n\n");
    }

    gdt_init();
    idt_init();
    pic_init();
    fpu_init();
    klog(0xFF4ADE80, "[CPU ] GDT/TSS + 256-IDT + 8259 PIC + FPU/SSE initialized\n");

    char vendor[16], brand[64];
    read_cpu_info(vendor, brand);
    const char *b = brand;
    while (*b == ' ') ++b;
    klog(0xFF7DD3FC, "[CPU ] %s (%s)\n", b, vendor);

    pmm_init(memmap_request.response, hhdm_request.response->offset);
    vmm_init(memmap_request.response,
             hhdm_request.response->offset,
             kaddr_request.response->physical_base,
             kaddr_request.response->virtual_base);
    heap_init(16);
    klog(0xFF7DD3FC, "[MEM ] PMM (%llu MiB free) + VMM (CR3=0x%llx, NX=%s) + Heap ready\n",
         (unsigned long long)((pmm_free_pages_count() * PAGE_SIZE) / (1024ULL * 1024ULL)),
         (unsigned long long)vmm_get_kernel_pml4(),
         vmm_nx_enabled() ? "ON" : "OFF");

    timer_init(100);
    acpi_init(rsdp_request.response ? rsdp_request.response->address : 0);
    ps2_init((int32_t)fbw, (int32_t)fbh);
    smp_init(mp_request.response);
    klog(0xFF4ADE80, "[SMP ] %u / %u CPU core(s) online (LAPIC=0x%llx)\n",
         smp_online_count(), smp_cpu_count(), (unsigned long long)smp_lapic_base());

    pci_scan();
    klog(0xFF7DD3FC, "[HW  ] PCI scan complete: %d device function(s) found\n", pci_device_count());

    syscall_init();
    if (console_only) syscall_set_gui_enabled(0);
    vfs_init();

    if (module_request.response && module_request.response->module_count > 0) {
        for (uint64_t i = 0; i < module_request.response->module_count; ++i) {
            const struct limine_file *mod = module_request.response->modules[i];
            int loaded = 0;
            if (tar_load_ramdisk(mod->address, (size_t)mod->size, "/ramdisk", &loaded) == 0) {
                klog(0xFF4ADE80, "[RAM ] Loaded Limine module '%s' (%llu B, %d file(s) -> /ramdisk)\n",
                     mod->path ? mod->path : "initrd.tar",
                     (unsigned long long)mod->size, loaded);
            }
        }
    }

    if (ahci_init() == 0) {
        mount_internal("SATA");
        int restored = ahci_vfs_load();
        klog(0xFF4ADE80, "[DISK] SATA AHCI '%s' (%llu MiB) | Restored %d file(s)\n",
             ahci_model(), (unsigned long long)((ahci_sector_count() * 512ULL) / (1024ULL * 1024ULL)),
             restored > 0 ? restored : 0);
    }
    if (nvme_init() == 0) {
        if (!ahci_is_ready()) mount_internal("NVMe");
        klog(0xFF4ADE80, "[NVME] %s (%llu MiB) ready\n",
             nvme_model(), (unsigned long long)((nvme_sector_count() * 512ULL) / (1024ULL * 1024ULL)));
    }
    if (xhci_init() == 0) {
        klog(0xFF4ADE80, "[USB ] xHCI USB 3.0 ready (%d HID device(s))\n", xhci_hid_device_count());
        char umsg[160];
        while (usbvol_poll(umsg, sizeof(umsg)))
            klog(0xFF4ADE80, "[USB ] %s\n", umsg);
        find_boot_stick();
        /* No built-in disk of our own: a stick present at start also serves as /disk (settings,
         * downloads), first of all the one MariniOS was started from */
        if (fat32_disk_volume() == FAT32_NONE) {
            if (fat32_boot_volume() > 0) fat32_use_as_disk(fat32_boot_volume());
            else for (int i = 0; i < XHCI_MAX_MSC; ++i)
                if (usbvol_mounted(i)) { fat32_use_as_disk(i + 1); break; }
        }
    }
    if (audio_init() == 0) {
        klog(0xFF4ADE80, "[SND ] %s Audio ready\n", audio_driver_name());
    }

    sched_init();
    stream_init();

    int hb_pid = sched_spawn_kernel("worker_hb", worker_hb_task, NULL);
    klog(0xFF4ADE80, "[SYS ] VFS + Syscalls (%s + int 0x80) + Preemptive Scheduler ready (worker PID %d)\n",
         syscall_msr_enabled() ? "SYSCALL/SYSRET" : "MSR off", hb_pid);

    __asm__ volatile("sti");

    uint64_t t0 = timer_ticks();
    timer_sleep_ms(60);
    uint64_t t1 = timer_ticks();
    if (t1 <= t0)
        kernel_panic("PIT timer IRQ0 did not fire!");
    klog(0xFF4ADE80, "[TEST] PIT 100Hz IRQ0 verified (ticks %llu -> %llu)\n",
         (unsigned long long)t0, (unsigned long long)t1);

    /* Initialize NIC + DHCP/ARP after STI so PIT timers advance during DHCP handshake */
    net_init();
    if (net_is_ready()) {
        uint32_t ip = 0, gw = 0, dns = 0;
        char ips[24], gws[24];
        net_get_info(0, &ip, &gw, &dns, 0, 0);
        net_format_ipv4(ip, ips, sizeof(ips));
        net_format_ipv4(gw, gws, sizeof(gws));
        klog(0xFF4ADE80, "[NET ] %s (%s) IP=%s GW=%s\n",
             net_driver_name(), net_dhcp_bound() ? "DHCP" : "Static", ips, gws);
    }

    int r3_pid = elf_exec("/bin/hello.elf", "hello.elf");
    klog(0xFF4ADE80, "[PROC] Boot selftest launched Ring-3 ELF /bin/hello.elf (PID %d)\n", r3_pid);
    sched_sleep_ms(120);

    if (console_only) {
        console_run();
    }

    if (fb_enable_backbuffer() != 0)
        kernel_panic("Failed to allocate GUI backbuffer");
    fb_load_saved_mode();
    klog(0xFF38BDF8, "[GUI ] Backbuffer enabled, starting Desktop Window Manager...\n");

    gui_run(b, vendor);
}
