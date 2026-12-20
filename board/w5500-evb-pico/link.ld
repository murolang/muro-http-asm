/* W5500-EVB-Pico (RP2040 + W25Q16JV 2 MiB QSPI flash + 264 KiB SRAM).
   The chip has 2 MiB flash and 264 KiB SRAM; we keep the RAM region at
   64 KiB (with an 8 KiB stack reservation) so this hardware image stays
   inside the same 128 KiB flash / 64 KiB RAM / 8 KiB stack / 0 heap budget
   as the QEMU image. */

MEMORY
{
  FLASH (rx) : ORIGIN = 0x10000000, LENGTH = 2048K
  RAM (rwx)  : ORIGIN = 0x20000000, LENGTH = 64K
}

ENTRY(Reset_Handler)

SECTIONS
{
  .boot2 : {
    _sboot2 = .;
    KEEP(*(.boot2))
    _eboot2 = .;
  } > FLASH

  ASSERT(_eboot2 - _sboot2 == 256, "boot2 must be exactly 256 bytes")

  .isr_vector : {
    _sisr = .;
    KEEP(*(.isr_vector))
  } > FLASH

  ASSERT(_sisr == 0x10000100, "isr_vector must start at 0x10000100")

  .text : {
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH

  .data : {
    _sdata = .;
    *(.data*)
    . = ALIGN(4);
    _edata = .;
  } > RAM AT > FLASH

  _sidata = LOADADDR(.data);

  .bss : {
    _sbss = .;
    *(.bss*)
    *(COMMON)
    . = ALIGN(4);
    _ebss = .;
  } > RAM

  _stack_top = ORIGIN(RAM) + LENGTH(RAM);
  _stack_limit = _stack_top - 8K;

  ASSERT(_ebss <= _stack_limit, "ram overlaps stack")

  /DISCARD/ : {
    *(.ARM.exidx*)
    *(.ARM.extab*)
  }
}
