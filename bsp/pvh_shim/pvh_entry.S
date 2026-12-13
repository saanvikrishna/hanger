/*
 * HANGAR PVH Boot Shim - 32-bit PVH Entry -> 64-bit Long Mode Trampoline
 *
 * Implements the Xen PVH ELF Note (XEN_ELFNOTE_PHYS32_ENTRY = 18) in an
 * ELF64 (x86_64) binary, as required by Firecracker and QEMU microvm (qboot).
 *
 * On entry from hypervisor:
 *   - CPU is in 32-bit flat protected mode, paging off, interrupts off
 *   - %ebx contains physical address of struct hvm_start_info
 */

.section .note.Xen, "a", @note
.align 4
    .long 4                     /* namesz: "Xen\0" */
    .long 4                     /* descsz: 4 bytes (32-bit phys entry addr) */
    .long 18                    /* type: XEN_ELFNOTE_PHYS32_ENTRY */
    .asciz "Xen"
    .align 4
    .long _pvh_start

.section .text.boot, "ax"
.code32
.globl _pvh_start
.type _pvh_start, @function
_pvh_start:
    cli
    cld

    /* Save hvm_start_info pointer (%ebx) in %esi */
    movl %ebx, %esi

    /* Set up the initial 32-bit stack */
    movl $_pvh_stack_top, %esp

    /* Clear BSS (includes page tables) */
    movl $_bss_start, %edi
    movl $_bss_end, %ecx
    subl %edi, %ecx
    xorl %eax, %eax
    rep stosb

    /* Build identity-mapped 4-level page tables for first 4 GiB (2 MiB pages) */
    /* PML4[0] -> PDPT */
    movl $_pvh_pdpt, %eax
    orl $0x03, %eax             /* Present + Writable */
    movl %eax, _pvh_pml4

    /* PDPT[0..3] -> PD[0..3] */
    movl $_pvh_pd0, %eax
    orl $0x03, %eax
    movl %eax, _pvh_pdpt + 0

    movl $_pvh_pd1, %eax
    orl $0x03, %eax
    movl %eax, _pvh_pdpt + 8

    movl $_pvh_pd2, %eax
    orl $0x03, %eax
    movl %eax, _pvh_pdpt + 16

    movl $_pvh_pd3, %eax
    orl $0x03, %eax
    movl %eax, _pvh_pdpt + 24

    /* Fill 4 PDs * 512 entries = 2048 * 2 MiB = 4 GiB */
    movl $_pvh_pd0, %edi
    movl $0x83, %eax            /* Present + Writable + PageSize (2 MiB) */
    xorl %edx, %edx             /* High 32 bits of physical address */
    movl $2048, %ecx
.Lfill_pd:
    movl %eax, (%edi)
    movl %edx, 4(%edi)
    addl $0x200000, %eax
    adcl $0, %edx
    addl $8, %edi
    loop .Lfill_pd

    /* Load CR3 with PML4 */
    movl $_pvh_pml4, %eax
    movl %eax, %cr3

    /* Enable PAE (CR4.PAE = bit 5) */
    movl %cr4, %eax
    orl $(1 << 5), %eax
    movl %eax, %cr4

    /* Enable Long Mode in EFER MSR (0xC0000080, LME = bit 8) */
    movl $0xC0000080, %ecx
    rdmsr
    orl $(1 << 8), %eax
    wrmsr

    /* Enable Paging (CR0.PG = bit 31) and Protected Mode (CR0.PE = bit 0) */
    movl %cr0, %eax
    orl $((1 << 31) | (1 << 0)), %eax
    movl %eax, %cr0

    /* Load 64-bit GDT and far jump to 64-bit code segment */
    lgdt _pvh_gdt64_ptr
    ljmp $0x08, $_pvh_long_mode

.code64
_pvh_long_mode:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    movq $_pvh_stack_top, %rsp

    /* Zero-extend 32-bit hvm_start_info pointer from %esi into %rdi (arg0) */
    movl %esi, %edi
    call pvh_main

.Lhalt64:
    hlt
    jmp .Lhalt64

/*
 * void pvh_handoff_mb1(uint64_t entry, uint32_t mb_info)   (rdi, rsi)
 *
 * QNX 8.0's x86_64 startup entry point (the IFS ELF e_entry) is 64-bit code:
 * it is entered in long mode with EAX = 0x2BADB002 and EBX = &multiboot_info,
 * on the shim's identity-mapped page tables (which the Multiboot memory map
 * marks reserved, so startup never allocates over them).
 */
.globl pvh_handoff_mb1
.type pvh_handoff_mb1, @function
pvh_handoff_mb1:
    cli
    movq %rdi, %rcx
    movl %esi, %ebx
    movl $0x2BADB002, %eax
    jmp *%rcx

.section .rodata
.align 16
_pvh_gdt64:
    .quad 0x0000000000000000    /* 0x00: null */
    .quad 0x00AF9A000000FFFF    /* 0x08: 64-bit code (L=1, D=0, P=1, S=1, Type=0xA) */
    .quad 0x00CF92000000FFFF    /* 0x10: 64-bit data */
_pvh_gdt64_ptr:
    .word . - _pvh_gdt64 - 1
    .quad _pvh_gdt64

.section .bss
.align 4096
_pvh_pml4:
    .skip 4096
_pvh_pdpt:
    .skip 4096
_pvh_pd0:
    .skip 4096
_pvh_pd1:
    .skip 4096
_pvh_pd2:
    .skip 4096
_pvh_pd3:
    .skip 4096

.align 16
_pvh_stack_bottom:
    .skip 16384
_pvh_stack_top:

.section .note.GNU-stack, "", @progbits
