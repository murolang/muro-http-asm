.syntax unified
.cpu cortex-m0plus
.thumb

.equ PPB_VTOR, 0xe000ed08

.section .isr_vector, "a"
.align 2
.global isr_vector
.type isr_vector, %object
isr_vector:
  .word _stack_top
  .word Reset_Handler
  .word NMI_Handler
  .word HardFault_Handler
  .word Default_Handler
  .word Default_Handler
  .word Default_Handler
  .word 0
  .word 0
  .word 0
  .word 0
  .word Default_Handler
  .word Default_Handler
  .word 0
  .word Default_Handler
  .word SysTick_Handler
.size isr_vector, .-isr_vector

.section .text.Reset_Handler, "ax", %progbits
.align 2
.global Reset_Handler
.type Reset_Handler, %function
.thumb_func
Reset_Handler:
  cpsid i

  ldr r0, =_stack_top
  mov sp, r0

  /* Point VTOR at this image's vector table (also covers SWD direct boot). */
  ldr r0, =isr_vector
  ldr r1, =PPB_VTOR
  str r0, [r1]

  /* Copy .data from XIP flash into SRAM. */
  ldr r0, =_sidata
  ldr r1, =_sdata
  ldr r2, =_edata
  b 2f
1:
  ldr r3, [r0]
  adds r0, r0, #4
  str r3, [r1]
  adds r1, r1, #4
2:
  cmp r1, r2
  bcc 1b

  /* Zero .bss. */
  movs r3, #0
  ldr r1, =_sbss
  ldr r2, =_ebss
  b 4f
3:
  str r3, [r1]
  adds r1, r1, #4
4:
  cmp r1, r2
  bcc 3b

  /* Paint the 8 KiB stack reservation for high-water tracking. */
  ldr r0, =_stack_limit
  ldr r1, =_stack_top
  ldr r2, =0xA5A5A5A5
  b 6f
5:
  str r2, [r0]
  adds r0, r0, #4
6:
  cmp r0, r1
  bcc 5b

  cpsie i
  bl main
7:
  b 7b
  .ltorg
.size Reset_Handler, .-Reset_Handler

.section .note.GNU-stack, "", %progbits
