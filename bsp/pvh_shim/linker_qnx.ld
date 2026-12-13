OUTPUT_FORMAT("elf64-x86-64")
ENTRY(_pvh_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
    qnx  PT_LOAD FLAGS(7);
    note PT_NOTE FLAGS(4);
}

SECTIONS
{
    . = 0x00100000;

    .text : AT(0x00100000) {
        *(.text.boot)
        *(.text*)
    } :text

    .rodata : ALIGN(4096) {
        *(.rodata*)
    } :text

    .note.Xen : ALIGN(4) {
        *(.note.Xen)
    } :text :note

    .data : ALIGN(4096) {
        *(.data*)
    } :data

    .bss : ALIGN(4096) {
        _bss_start = .;
        *(.bss*)
        *(COMMON)
        _bss_end = .;
    } :data

    . = 0x00400200;
    .qnx_ifs 0x00400200 : AT(0x00400200) {
        _qnx_ifs_start = .;
        *(.qnx_ifs)
        _qnx_ifs_end = .;
    } :qnx
}
