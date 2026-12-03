OUTPUT_FORMAT("elf32-tradbigmips")
OUTPUT_ARCH(mips)
ENTRY(receiver_entry)
SECTIONS {
    . = 0xa1000000;
    .text : { KEEP(*(.entry)) *(.text*) }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }
    . = ALIGN(4);
    __file_end = .;
    .bss (NOLOAD) : { *(.bss*) *(COMMON) }
    __end = .;
    ASSERT(__end <= 0xa1008000, "receiver exceeds reserved code/data region")
    /DISCARD/ : { *(.comment) *(.note*) *(.reginfo) *(.MIPS.abiflags) *(.pdr) *(.gnu.attributes) }
}
