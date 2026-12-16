/*
 * DustyXBCloner standalone XBE linker script (i686 split .text + .data at 0x00011000)
 *
 * XBE headers occupy 0x00010000..0x00010FFF (4 KiB).
 * .text (RX) begins at 0x00011000; .data (RW, including .kthunks and .bss)
 * starts on the next 4 KiB page boundary, matching hardware-proven probe1.ld.
 */
ENTRY(_start)

PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x00011000;

    .text : ALIGN(16) {
        *(.text.entry)
        *(.text .text.*)
        *(.rodata .rodata.*)
    } :text

    . = ALIGN(0x1000);

    .data : ALIGN(16) {
        *(.kthunks)
        *(.data .data.*)
    } :data

    . = ALIGN(4);
    __bss_start = .;
    .bss (NOLOAD) : ALIGN(16) {
        *(.bss .bss.*)
        *(COMMON)
    } :data
    . = ALIGN(4);
    __bss_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
    }
}
