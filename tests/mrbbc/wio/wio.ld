/* The memory of the Wio Terminal's ATSAMD51P19 (512 KiB flash at 0, 192 KiB SRAM at 0x20000000), for the test ELF that
 * tests/mrbbc/wio/build.sh --elf links and qemu-system-arm -M mps2-an386 runs (that board has more memory at the same
 * addresses: the program is held to the Wio's). startup.c is the vector table and the reset handler. The heap (newlib's
 * malloc) grows from `end` up to mrbbc_wio_heap_limit, below the main stack (MRBBC_WIO_STACK, 24 KiB, at the top of the
 * SRAM); startup.c's _sbrk checks that limit instead of the stack pointer, which is in the heap while a fiber runs. */
MEMORY
{
  FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 512K
  RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 192K
}
ENTRY(mrbbc_wio_reset)
_estack = ORIGIN(RAM) + LENGTH(RAM);
MRBBC_WIO_STACK = DEFINED(MRBBC_WIO_STACK) ? MRBBC_WIO_STACK : 24K;
mrbbc_wio_heap_limit = _estack - MRBBC_WIO_STACK;

SECTIONS
{
  .text :
  {
    KEEP(*(.isr_vector))
    *(.text .text.*)
    *(.rodata .rodata.*)
    KEEP(*(.init))
    KEEP(*(.fini))
    . = ALIGN(4);
  } > FLASH
  .ARM.extab : { *(.ARM.extab* .gnu.linkonce.armextab.*) } > FLASH
  .ARM.exidx : { __exidx_start = .; *(.ARM.exidx* .gnu.linkonce.armexidx.*) __exidx_end = .; } > FLASH
  .preinit_array : { PROVIDE_HIDDEN(__preinit_array_start = .); KEEP(*(.preinit_array*)) PROVIDE_HIDDEN(__preinit_array_end = .); } > FLASH
  .init_array : { PROVIDE_HIDDEN(__init_array_start = .); KEEP(*(SORT(.init_array.*))) KEEP(*(.init_array*)) PROVIDE_HIDDEN(__init_array_end = .); } > FLASH
  .fini_array : { PROVIDE_HIDDEN(__fini_array_start = .); KEEP(*(SORT(.fini_array.*))) KEEP(*(.fini_array*)) PROVIDE_HIDDEN(__fini_array_end = .); } > FLASH
  _sidata = LOADADDR(.data);
  .data :
  {
    . = ALIGN(8);
    _sdata = .;
    *(.data .data.*)
    . = ALIGN(8);
    _edata = .;
  } > RAM AT > FLASH
  .bss (NOLOAD) :
  {
    . = ALIGN(8);
    _sbss = .;
    __bss_start__ = .;
    *(.bss .bss.*)
    *(COMMON)
    . = ALIGN(8);
    _ebss = .;
    __bss_end__ = .;
  } > RAM
  . = ALIGN(8);
  end = .;
  PROVIDE(_end = .);
  ASSERT(end <= mrbbc_wio_heap_limit, "the static data does not leave room for the main stack")
}
