.syntax unified
.cpu cortex-m0plus
.thumb

/* Minimal RP2040 stage-2 bootloader using universal SPI 03h XIP read.
   Works on Winbond W25Q16JV (W5500-EVB-Pico) and any SPI NOR flash without
   modifying flash status registers. Padded to 252 bytes plus a 4-byte
   little-endian MPEG-2 CRC-32 checksum by scripts/pad-boot2.py. */

.equ XIP_SSI_BASE,        0x18000000
.equ SSI_CTRLR0_OFFSET,   0x00
.equ SSI_CTRLR1_OFFSET,   0x04
.equ SSI_SSIENR_OFFSET,   0x08
.equ SSI_BAUDR_OFFSET,    0x14
.equ SSI_SPI_CTRLR0_OFF,  0xf4

.equ PPB_BASE,            0xe0000000
.equ M0PLUS_VTOR_OFFSET,  0xed08
.equ APP_VECTOR_TABLE,    0x10000100

/* CTRLR0: SPI_FRF=0 (STD), DFS_32=31 (32-bit frames), TMOD=3 (EEPROM read) */
.equ CTRLR0_XIP,          0x001f0300
/* SPI_CTRLR0: XIP_CMD=0x03, WAIT_CYCLES=0, INST_L=2 (8-bit), ADDR_L=6 (24-bit), TRANS_TYPE=0 */
.equ SPI_CTRLR0_XIP,      0x03000218
/* BAUDR=4 -> 125 MHz / 4 = 31.25 MHz (W25Q16JV 03h max is 50 MHz) */
.equ SSI_CLKDIV,          4

.section .boot2, "ax", %progbits
.align 2
.global _stage2_boot
.type _stage2_boot, %function
.thumb_func
_stage2_boot:
  push {lr}

  ldr r3, =XIP_SSI_BASE

  /* Disable SSI to allow configuration updates. */
  movs r1, #0
  str r1, [r3, #SSI_SSIENR_OFFSET]

  /* Configure clock divider and 1-frame (32-bit) EEPROM read. */
  movs r1, #SSI_CLKDIV
  str r1, [r3, #SSI_BAUDR_OFFSET]

  ldr r1, =CTRLR0_XIP
  str r1, [r3, #SSI_CTRLR0_OFFSET]

  movs r1, #0
  str r1, [r3, #SSI_CTRLR1_OFFSET]

  ldr r1, =SPI_CTRLR0_XIP
  ldr r0, =(XIP_SSI_BASE + SSI_SPI_CTRLR0_OFF)
  str r1, [r0]

  /* Re-enable SSI in XIP mode. */
  movs r1, #1
  str r1, [r3, #SSI_SSIENR_OFFSET]

  /* Cold boot from BootROM passes lr == 0; jump to app vector table at 0x10000100. */
  pop {r0}
  cmp r0, #0
  beq 1f
  bx r0

1:
  ldr r0, =APP_VECTOR_TABLE
  ldr r1, =(PPB_BASE + M0PLUS_VTOR_OFFSET)
  str r0, [r1]
  ldmia r0, {r0, r1}
  msr msp, r0
  bx r1

  .ltorg
.size _stage2_boot, .-_stage2_boot

.section .note.GNU-stack, "", %progbits
