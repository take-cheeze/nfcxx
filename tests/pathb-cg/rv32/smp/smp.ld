ENTRY(_start)
SECTIONS
{
  . = 0x80000000;
  .text : { *(.text.start) *(.text .text.*) }
  .rodata : { *(.rodata .rodata.* .srodata .srodata.*) }
  .init_array : { PROVIDE(__init_array_start = .); KEEP(*(SORT_BY_INIT_PRIORITY(.init_array.*))) KEEP(*(.init_array)) PROVIDE(__init_array_end = .); }
  .gcc_except_table : { *(.gcc_except_table .gcc_except_table.*) }
  .eh_frame : { KEEP(*(.eh_frame)) }
  .data : { *(.data .data.*) __global_pointer$ = . + 0x800; *(.sdata .sdata.*) }
  .tdata : { . = ALIGN(8); __tdata_start = .; *(.tdata .tdata.*) . = ALIGN(4); __tdata_end = .; }
  .tbss : { *(.tbss .tbss.* .tcommon) }
  .bss : { . = ALIGN(8); __bss_start = .; *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) . = ALIGN(4); __bss_end = .; }
  . = ALIGN(16);
  __stacks = .;
  . += 4 * 0x4000;
  __tls_blocks = .;
  . += 4 * 256;
  ASSERT(SIZEOF(.tdata) + SIZEOF(.tbss) <= 256, "the thread-local block is too small")
}
