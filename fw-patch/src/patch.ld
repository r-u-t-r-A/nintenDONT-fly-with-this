/* Patch area: directly after the stock image, below the moved heap start.
 * PATCH_BASE and PATCH_END come from the Makefile. */
MEMORY { patch (rx) : ORIGIN = PATCH_BASE, LENGTH = PATCH_END - PATCH_BASE }
ENTRY(fpv_ioctl)
SECTIONS
{
    .text : { KEEP(*(.text.entry)) *(.text*) *(.rodata*) } > patch
    .data : { *(.data*) *(.bss*) *(COMMON) *(.got*) } > patch
    ASSERT(SIZEOF(.data) == 0, "patch must not use writable data")
    ASSERT(fpv_ioctl == PATCH_BASE, "entry must be at PATCH_BASE")
    /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
}
