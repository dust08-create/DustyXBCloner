/*
 * DustyXBCloner standalone XBE linker script (i686 flat image at 0x00011000)
 *
 * XBE headers occupy 0x00010000..0x00010FFF (4 KiB).
 * The primary RWX preloaded section begins at 0x00011000.
 */
ENTRY(_start)

SECTIONS
{
    . = 0x00011000;

    .text : ALIGN(16) {
        *(.text.entry)
        *(.text .text.*)
    }

    .rodata : ALIGN(16) {
        *(.rodata .rodata.*)
    }

    .kthunks : ALIGN(4) {
        *(.kthunks)
    }

    .data : ALIGN(16) {
        *(.data .data.*)
    }

    . = ALIGN(4);
    __bss_start = .;
    .bss (NOLOAD) : ALIGN(16) {
        *(.bss .bss.*)
        *(COMMON)
    }
    . = ALIGN(4);
    __bss_end = .;

    /DISCARD/ : {
        *(.comment)
        *(.note.*)
        *(.eh_frame)
    }
}
