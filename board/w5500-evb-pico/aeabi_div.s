.syntax unified
.cpu cortex-m0
.thumb

/* Cortex-M0/M0+ (ARMv6-M) has no hardware UDIV/SDIV instruction.
   Supply AAPCS 32-bit integer division helpers for freestanding C code
   (lwIP, UART/W5500 drivers). Pure Thumb-1, zero heap, zero libc. */

.section .text.__aeabi_uidivmod, "ax", %progbits
.align 2
.global __aeabi_uidiv
.global __aeabi_uidivmod
.type __aeabi_uidiv, %function
.type __aeabi_uidivmod, %function
.thumb_func
/* r0 = numerator, r1 = denominator -> r0 = quotient, r1 = remainder */
__aeabi_uidiv:
__aeabi_uidivmod:
  cmp r1, #0
  beq 5f
  push {r4, lr}
  movs r2, #0
  movs r3, #0
  movs r4, #32
1:
  lsls r0, r0, #1
  adcs r3, r3, r3
  bcs 2f
  cmp r3, r1
  bcc 3f
2:
  subs r3, r3, r1
  lsls r2, r2, #1
  adds r2, r2, #1
  b 4f
3:
  lsls r2, r2, #1
4:
  subs r4, r4, #1
  bne 1b
  movs r0, r2
  movs r1, r3
  pop {r4, pc}
5:
  movs r1, r0
  movs r0, #0
  bx lr
.size __aeabi_uidivmod, .-__aeabi_uidivmod

.section .text.__aeabi_idivmod, "ax", %progbits
.align 2
.global __aeabi_idiv
.global __aeabi_idivmod
.type __aeabi_idiv, %function
.type __aeabi_idivmod, %function
.thumb_func
/* Signed 32-bit division truncated toward zero (C99/C11 & AAPCS).
   r0 = numerator, r1 = denominator -> r0 = quotient, r1 = remainder. */
__aeabi_idiv:
__aeabi_idivmod:
  cmp r1, #0
  beq 5f
  push {r4, r5, lr}
  movs r4, r0
  movs r5, r0
  eors r5, r5, r1
  cmp r0, #0
  bge 1f
  rsbs r0, r0, #0
1:
  cmp r1, #0
  bge 2f
  rsbs r1, r1, #0
2:
  bl __aeabi_uidivmod
  cmp r5, #0
  bge 3f
  rsbs r0, r0, #0
3:
  cmp r4, #0
  bge 4f
  rsbs r1, r1, #0
4:
  pop {r4, r5, pc}
5:
  movs r1, r0
  movs r0, #0
  bx lr
.size __aeabi_idivmod, .-__aeabi_idivmod

.section .note.GNU-stack, "", %progbits
