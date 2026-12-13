/*
 * HANGAR PVH Boot Shim - Early Console, Start Info Parser, and Multiboot1 Handoff
 */

#include <stdint.h>
#include <stddef.h>

#define HVM_START_MAGIC_VALUE 0x336ec578
#define COM1_PORT 0x3f8
#define HANGAR_BOOT_INFO_TEMPLATE 0x31494248u /* "HBI1": unpatched bootinfo.dat */
#define HANGAR_BOOT_INFO_PATCHED  1u

#ifdef QNX_HANDOFF
/* Bounds of the embedded QNX IFS payload (linker_qnx.ld). */
extern char _qnx_ifs_start[], _qnx_ifs_end[];
extern char _bss_end[];
void pvh_handoff_mb1(uint64_t entry, uint32_t mb_info) __attribute__((noreturn));
#endif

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

static uint8_t acpi_checksum(const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + p[i]);
    }
    return (uint8_t)(0u - sum);
}

struct acpi_rsdp {
    char sig[8];
    uint8_t checksum;
    char oem_id[6];
    uint8_t revision;
    uint32_t rsdt_addr;
} __attribute__((packed));

struct acpi_sdt_hdr {
    char sig[4];
    uint32_t length;
    uint8_t revision;
    uint8_t checksum;
    char oem_id[6];
    char oem_table_id[8];
    uint32_t oem_revision;
    uint32_t creator_id;
    uint32_t creator_revision;
} __attribute__((packed));

struct acpi_madt {
    struct acpi_sdt_hdr hdr;
    uint32_t lapic_addr;
    uint32_t flags;
    /* Entry 0: Processor Local APIC (type=0, len=8) */
    uint8_t lapic_type;
    uint8_t lapic_len;
    uint8_t acpi_proc_id;
    uint8_t apic_id;
    uint32_t lapic_flags;
    /* Entry 1: I/O APIC (type=1, len=12) */
    uint8_t ioapic_type;
    uint8_t ioapic_len;
    uint8_t ioapic_id;
    uint8_t reserved;
    uint32_t ioapic_addr;
    uint32_t gsi_base;
} __attribute__((packed));

/* Install minimal ACPI 1.0 RSDP/RSDT/MADT in EBDA (0xD0000) if absent, so startup-apic configures IOAPIC GSI 0..23 */
__attribute__((unused)) static void ensure_acpi_madt(uint64_t rsdp_paddr) {
    if (rsdp_paddr != 0) {
        return;
    }
    /* Skip if hypervisor/firmware (e.g. QEMU qboot) already placed RSDP in BIOS area */
    for (uintptr_t a = 0x000E0000ULL; a < 0x00100000ULL; a += 16) {
        const char *p = (const char *)a;
        if (p[0]=='R'&&p[1]=='S'&&p[2]=='D'&&p[3]==' '&&
            p[4]=='P'&&p[5]=='T'&&p[6]=='R'&&p[7]==' ') {
            return;
        }
    }

    struct acpi_rsdp *rsdp = (struct acpi_rsdp *)0x000D0000ULL;
    struct {
        struct acpi_sdt_hdr hdr;
        uint32_t entry0;
    } __attribute__((packed)) *rsdt = (void *)0x000D0100ULL;
    struct acpi_madt *madt = (struct acpi_madt *)0x000D0200ULL;

    for (size_t i = 0; i < sizeof(*rsdp); i++) ((uint8_t *)rsdp)[i] = 0;
    for (size_t i = 0; i < sizeof(*rsdt); i++) ((uint8_t *)rsdt)[i] = 0;
    for (size_t i = 0; i < sizeof(*madt); i++) ((uint8_t *)madt)[i] = 0;

    /* MADT ("APIC") */
    madt->hdr.sig[0] = 'A'; madt->hdr.sig[1] = 'P'; madt->hdr.sig[2] = 'I'; madt->hdr.sig[3] = 'C';
    madt->hdr.length = sizeof(*madt);
    madt->hdr.revision = 1;
    madt->hdr.oem_id[0] = 'H'; madt->hdr.oem_id[1] = 'A'; madt->hdr.oem_id[2] = 'N';
    madt->hdr.oem_id[3] = 'G'; madt->hdr.oem_id[4] = 'A'; madt->hdr.oem_id[5] = 'R';
    madt->lapic_addr = 0xFEE00000u;
    madt->flags = 1u; /* PCAT_COMPAT */
    madt->lapic_type = 0u;
    madt->lapic_len = 8u;
    madt->acpi_proc_id = 0u;
    madt->apic_id = 0u;
    madt->lapic_flags = 1u; /* Enabled */
    madt->ioapic_type = 1u;
    madt->ioapic_len = 12u;
    madt->ioapic_id = 2u;
    madt->ioapic_addr = 0xFEC00000u;
    madt->gsi_base = 0u;
    madt->hdr.checksum = acpi_checksum(madt, sizeof(*madt));

    /* RSDT */
    rsdt->hdr.sig[0] = 'R'; rsdt->hdr.sig[1] = 'S'; rsdt->hdr.sig[2] = 'D'; rsdt->hdr.sig[3] = 'T';
    rsdt->hdr.length = sizeof(*rsdt);
    rsdt->hdr.revision = 1;
    rsdt->hdr.oem_id[0] = 'H'; rsdt->hdr.oem_id[1] = 'A'; rsdt->hdr.oem_id[2] = 'N';
    rsdt->hdr.oem_id[3] = 'G'; rsdt->hdr.oem_id[4] = 'A'; rsdt->hdr.oem_id[5] = 'R';
    rsdt->entry0 = (uint32_t)(uintptr_t)madt;
    rsdt->hdr.checksum = acpi_checksum(rsdt, sizeof(*rsdt));

    /* RSDP */
    const char *sig = "RSD PTR ";
    for (int i = 0; i < 8; i++) rsdp->sig[i] = sig[i];
    rsdp->oem_id[0] = 'H'; rsdp->oem_id[1] = 'A'; rsdp->oem_id[2] = 'N';
    rsdp->oem_id[3] = 'G'; rsdp->oem_id[4] = 'A'; rsdp->oem_id[5] = 'R';
    rsdp->revision = 0;
    rsdp->rsdt_addr = (uint32_t)(uintptr_t)rsdt;
    rsdp->checksum = acpi_checksum(rsdp, sizeof(*rsdp));

    /* Point BDA EBDA segment (0x40E) to 0xD000 (phys 0xD0000) */
    uintptr_t ebda_addr = 0x0000040EULL;
    __asm__ ("" : "+r"(ebda_addr)); /* opaque low-memory address: BIOS data area */
    *(volatile uint16_t *)ebda_addr = 0xD000u;

    serial_puts("[HANGAR-PVH] installed ACPI MADT @ 0xd0000 (EBDA=0xd000, IOAPIC=0xfec00000 GSI=0)\n");
}

struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
} __attribute__((packed));

struct multiboot_mmap_entry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} __attribute__((packed));

__attribute__((unused)) static void build_multiboot_info(const struct hvm_start_info *si, uint64_t ram_above_1m) {
    volatile struct multiboot_info *mb = (volatile struct multiboot_info *)(uintptr_t)0x000D1000ULL;
    volatile struct multiboot_mmap_entry *mb_mmap = (volatile struct multiboot_mmap_entry *)(uintptr_t)0x000D1100ULL;

    for (size_t i = 0; i < sizeof(*mb); i++) ((volatile uint8_t *)mb)[i] = 0;

    mb->flags = (1u << 0); /* MEMINFO */
    mb->mem_lower = 639u;
    mb->mem_upper = (uint32_t)(ram_above_1m / 1024ULL);

    if (si->cmdline_paddr != 0 && si->cmdline_paddr < 0x100000000ULL) {
        mb->flags |= (1u << 2); /* CMDLINE */
        mb->cmdline = (uint32_t)si->cmdline_paddr;
    }

    if (si->version >= 1 && si->memmap_paddr != 0 && si->memmap_entries > 0) {
        const struct hvm_memmap_table_entry *mm =
            (const struct hvm_memmap_table_entry *)(uintptr_t)si->memmap_paddr;
        /* The shim image, its page tables and stack ([0x100000, shim_end))
         * stay live until QNX startup installs its own: report them as
         * reserved so startup never hands that memory out. */
#ifdef QNX_HANDOFF
        const uint64_t shim_lo = 0x00100000ULL;
        const uint64_t shim_hi = ((uint64_t)(uintptr_t)_bss_end + 0xFFFULL) & ~0xFFFULL;
#else
        const uint64_t shim_lo = 0, shim_hi = 0;
#endif
        uint32_t count = 0;
        for (uint32_t i = 0; i < si->memmap_entries && count < 14; i++) {
            if (mm[i].size == 0) continue;
            uint64_t a = mm[i].addr, e = mm[i].addr + mm[i].size;
            uint32_t type = (mm[i].type == 1u) ? 1u : 2u;
            if (type == 1u && shim_hi > shim_lo && a < shim_hi && e > shim_lo) {
                uint64_t cut_lo = (a > shim_lo) ? a : shim_lo;
                uint64_t cut_hi = (e < shim_hi) ? e : shim_hi;
                const uint64_t lo[3] = {a, cut_lo, cut_hi};
                const uint64_t hi[3] = {cut_lo, cut_hi, e};
                for (int k = 0; k < 3; k++) {
                    if (hi[k] <= lo[k]) continue;
                    mb_mmap[count].size = 20u;
                    mb_mmap[count].addr = lo[k];
                    mb_mmap[count].len = hi[k] - lo[k];
                    mb_mmap[count].type = (k == 1) ? 2u : 1u;
                    count++;
                }
                continue;
            }
            mb_mmap[count].size = 20u;
            mb_mmap[count].addr = a;
            mb_mmap[count].len = mm[i].size;
            mb_mmap[count].type = type;
            count++;
        }
        if (count > 0) {
            mb->flags |= (1u << 6); /* MEM_MAP */
            mb->mmap_addr = 0x000D1100u;
            mb->mmap_length = count * (uint32_t)sizeof(struct multiboot_mmap_entry);
        }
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

        /* Locate the bootinfo.dat template inside the embedded QNX IFS: the
         * 8-byte signature followed by the unpatched-template version word.
         * Drivers never store the signature contiguously, so only
         * bootinfo.dat can match. */
        volatile struct hangar_boot_info *bi = NULL;
#ifdef QNX_HANDOFF
        uintptr_t scan_lo = (uintptr_t)_qnx_ifs_start;
        uintptr_t scan_hi = (uintptr_t)_qnx_ifs_end - sizeof(struct hangar_boot_info);
        for (uintptr_t addr = scan_lo; addr <= scan_hi; addr++) { /* mkifs does not align file data */
            const volatile char *s = (const volatile char *)addr;
            if (s[0]=='H'&&s[1]=='A'&&s[2]=='N'&&s[3]=='G'&&
                s[4]=='B'&&s[5]=='O'&&s[6]=='O'&&s[7]=='T' &&
                ((const volatile struct hangar_boot_info *)addr)->version == HANGAR_BOOT_INFO_TEMPLATE) {
                bi = (volatile struct hangar_boot_info *)addr;
                break;
            }
        }
        if (!bi) {
            serial_puts("[HANGAR-PVH] WARNING: bootinfo.dat template not found in IFS\n");
        }
#endif
        if (bi) {
            bi->version = HANGAR_BOOT_INFO_PATCHED;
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

    uint64_t ram_above_1m = 0;
    if (si->version >= 1 && si->memmap_paddr != 0 && si->memmap_entries > 0) {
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
            if (mm[i].type == 1 && mm[i].addr <= 0x00100000ULL &&
                mm[i].addr + mm[i].size > 0x00100000ULL) {
                uint64_t top = mm[i].addr + mm[i].size;
                uint64_t avail = top - 0x00100000ULL;
                if (avail > ram_above_1m) {
                    ram_above_1m = avail;
                }
            }
        }
    }

#ifdef QNX_HANDOFF
    build_multiboot_info(si, ram_above_1m);
    ensure_acpi_madt(si->rsdp_paddr);
#ifndef QNX_ENTRY
#define QNX_ENTRY 0x00402008ULL
#endif
    serial_puts("[HANGAR-PVH] Handing off to QNX 8.0 startup (MB1) @ ");
    serial_puthex64((uint64_t)QNX_ENTRY);
    serial_puts("...\n");
    pvh_handoff_mb1((uint64_t)QNX_ENTRY, 0x000D1000u);
#else
    /*
     * Standalone verification mode: emit HANGAR_READY for host/fleet tests.
     */
    serial_puts("HANGAR_READY\n");
#endif
}
