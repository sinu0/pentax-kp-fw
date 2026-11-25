ENTRY(kphb_boot_hook)

SECTIONS
{
    . = 0x40ff0000;
    .text : {
        *(.text.entry)
        *(.text*)
    }
    .rodata : ALIGN(4) {
        *(.rodata*)
    }
    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment*)
        *(.note*)
    }
}
