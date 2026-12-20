/* Flat flash layout for the host-side ARMv6-M differential harness.
   Links core/step.s, core/render.s, and the three WebSocket books with
   every exported symbol retained for symbol-table lookup by thumb_vm. */

MEMORY
{
  FLASH (rx) : ORIGIN = 0x00000000, LENGTH = 512K
}

SECTIONS
{
  .text 0x00000000 : {
    *(.text*)
    *(.rodata*)
    . = ALIGN(4);
  } > FLASH
}
