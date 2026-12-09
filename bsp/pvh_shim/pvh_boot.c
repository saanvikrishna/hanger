/*
 * HANGAR PVH Boot Shim - Early Console, Start Info Parser, and Multiboot1 Handoff
 */

#include <stdint.h>
#include <stddef.h>

#define HVM_START_MAGIC_VALUE 0x336ec578
#define COM1_PORT 0x3f8
#define HANGAR_BOOT_INFO_SIG "HANGBOOT"

struct hangar_boot_info {
    char sig[8];
    uint32_t version;
    char hangar_id[32];
    char cmdline[512];
} __attribute__((packed));

struct hvm_start_info {
    uint32_t magic;
    uint32_t version;
    uint32_t flags;
    uint32_t nr_modules;
    uint64_t modlist_paddr;
    uint64_t cmdline_paddr;
    uint64_t rsdp_paddr;
    uint64_t memmap_paddr;
    uint32_t memmap_entries;
    uint32_t reserved;
} __attribute__((packed));

struct hvm_memmap_table_entry {
    uint64_t addr;
    uint64_t size;
    uint32_t type;
    uint32_t reserved;
} __attribute__((packed));

static inline void outb(uint16_t port, uint8_t val) {
    __asm__ volatile ("outb %0, %1" : : "a"(val), "Nd"(port));
}

static inline uint8_t inb(uint16_t port) {
    uint8_t ret;
    __asm__ volatile ("inb %1, %0" : "=a"(ret) : "Nd"(port));
    return ret;
}

static void serial_init(void) {
    outb(COM1_PORT + 1, 0x00); /* Disable interrupts */
    outb(COM1_PORT + 3, 0x80); /* Enable DLAB */
    outb(COM1_PORT + 0, 0x01); /* 115200 baud (divisor 1) */
    outb(COM1_PORT + 1, 0x00);
    outb(COM1_PORT + 3, 0x03); /* 8N1 */
    outb(COM1_PORT + 2, 0xC7); /* Enable FIFO */
    outb(COM1_PORT + 4, 0x0B); /* IRQs enabled, RTS/DSR set */
}

static void serial_putc(char c) {
    if (c == '\n') {
        serial_putc('\r');
    }
    while ((inb(COM1_PORT + 5) & 0x20) == 0) {
        /* wait for THR empty */
    }
    outb(COM1_PORT, (uint8_t)c);
}

static void serial_puts(const char *s) {
    while (*s) {
        serial_putc(*s++);
    }
}

static void serial_puthex32(uint32_t v) {
    static const char hex[] = "0123456789abcdef";
    serial_puts("0x");
    for (int i = 28; i >= 0; i -= 4) {
        serial_putc(hex[(v >> i) & 0xf]);
    }
}

static void serial_puthex64(uint64_t v) {
    static const char hex[] = "0123456789abcdef";
    serial_puts("0x");
    for (int i = 60; i >= 0; i -= 4) {
        serial_putc(hex[(v >> i) & 0xf]);
    }
}

/* Parse virtio_mmio.device=<size>@<addr>:<irq> entries from cmdline */
static void log_virtio_cmdline(const char *cmdline) {
    const char *p = cmdline;
    int found = 0;
    while (p && *p) {
        if (p[0] == 'v' && p[1] == 'i' && p[2] == 'r' && p[3] == 't' &&
            p[4] == 'i' && p[5] == 'o' && p[6] == '_' && p[7] == 'm' &&
            p[8] == 'm' && p[9] == 'i' && p[10] == 'o' && p[11] == '.') {
            serial_puts("[HANGAR-PVH] discovered ");
            while (*p && *p != ' ') {
                serial_putc(*p++);
            }
            serial_puts("\n");
            found++;
        } else {
            p++;
        }
    }
    if (found == 0) {
        serial_puts("[HANGAR-PVH] no virtio_mmio.device= args in cmdline\n");
    }
}

void pvh_main(uint64_t start_info_paddr) {
    serial_init();
    serial_puts("\n[HANGAR-PVH] QNX 8.0 microVM PVH boot shim active\n");

    struct hvm_start_info *si = (struct hvm_start_info *)(uintptr_t)start_info_paddr;
    if (!si || si->magic != HVM_START_MAGIC_VALUE) {
        serial_puts("[HANGAR-PVH] ERROR: invalid hvm_start_info magic\n");
        return;
    }

    serial_puts("[HANGAR-PVH] hvm_start_info version=");
    serial_puthex32(si->version);
    serial_puts(" memmap_entries=");
    serial_puthex32(si->memmap_entries);
    serial_puts("\n");

    if (si->cmdline_paddr != 0) {
        const char *cmdline = (const char *)(uintptr_t)si->cmdline_paddr;
        serial_puts("[HANGAR-PVH] cmdline: ");
        serial_puts(cmdline);
        serial_puts("\n");
        log_virtio_cmdline(cmdline);

        /* Locate HANGBOOT slot inside embedded QNX IFS (0x400000..0x1800000) */
        volatile struct hangar_boot_info *bi = NULL;
        for (uintptr_t addr = 0x00400000; addr < 0x01800000; addr += 4) {
            const char *s = (const char *)addr;
            if (s[0]=='H'&&s[1]=='A'&&s[2]=='N'&&s[3]=='G'&&
                s[4]=='B'&&s[5]=='O'&&s[6]=='O'&&s[7]=='T') {
                bi = (volatile struct hangar_boot_info *)addr;
                break;
            }
        }
        if (bi) {
            bi->version = 1;
            for (int i = 0; i < 32; i++) bi->hangar_id[i] = 0;
            for (int i = 0; i < 511 && cmdline[i]; i++) {
                bi->cmdline[i] = cmdline[i];
                bi->cmdline[i + 1] = '\0';
            }
            const char *p = cmdline;
            while (*p) {
                if (p[0]=='h'&&p[1]=='a'&&p[2]=='n'&&p[3]=='g'&&p[4]=='a'&&p[5]=='r'&&
                    p[6]=='.'&&p[7]=='i'&&p[8]=='d'&&p[9]=='=') {
                    p += 10;
                    int k = 0;
                    while (*p && *p != ' ' && k < 31) {
                        bi->hangar_id[k++] = *p++;
                    }
                    bi->hangar_id[k] = '\0';
                    break;
                }
                p++;
            }
        }
    }

    if (si->memmap_paddr != 0 && si->memmap_entries > 0) {
        struct hvm_memmap_table_entry *mm =
            (struct hvm_memmap_table_entry *)(uintptr_t)si->memmap_paddr;
        for (uint32_t i = 0; i < si->memmap_entries && i < 16; i++) {
            serial_puts("[HANGAR-PVH] memmap[");
            serial_puthex32(i);
            serial_puts("]: base=");
            serial_puthex64(mm[i].addr);
            serial_puts(" size=");
            serial_puthex64(mm[i].size);
            serial_puts(" type=");
            serial_puthex32(mm[i].type);
            serial_puts("\n");
        }
    }

#ifdef QNX_HANDOFF
#ifndef QNX_ENTRY
#define QNX_ENTRY 0x00402008ULL
#endif
    serial_puts("[HANGAR-PVH] Handing off to QNX 8.0 startup @ ");
    serial_puthex64((uint64_t)QNX_ENTRY);
    serial_puts("...\n");
    void (*qnx_entry)(void) = (void (*)(void))(uintptr_t)QNX_ENTRY;
    qnx_entry();
#else
    /*
     * Standalone verification mode: emit HANGAR_READY for host/fleet tests.
     */
    serial_puts("HANGAR_READY\n");
#endif
}
