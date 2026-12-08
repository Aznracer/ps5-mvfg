/* reghook.c built with REG_ANY (no hook2): a flat blob, entry at 0, at most one page (the any loader's code space) */
SECTIONS
{
    . = 0;
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
    }
    /DISCARD/ : { *(.data*) *(.bss*) *(.comment) *(.note*) *(.eh_frame*) *(.debug*) *(.llvm*) *(.hook2text) }
}
