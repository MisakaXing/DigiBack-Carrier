ENTRY(r414_boot_beep)
SECTIONS
{
    . = 0;
    .text : {
        KEEP(*(.text.entry))
        *(.text*)
        *(.rodata*)
    }
    /DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}
