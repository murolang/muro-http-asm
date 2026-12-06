.syntax unified
.cpu cortex-m0
.thumb

@ Freestanding AAPCS helpers. The C library is not linked, and a later
@ clang may emit these names for aggregate copies even when the sources
@ call memcpy. The loops stay in assembly so the compiler cannot turn
@ them back into a call.

.section .text.__aeabi_memcpy, "ax", %progbits
.align 2
.global __aeabi_memcpy
.global __aeabi_memcpy4
.global __aeabi_memcpy8
.type __aeabi_memcpy, %function
.thumb_func
__aeabi_memcpy:
__aeabi_memcpy4:
__aeabi_memcpy8:
  cmp r2, #0
  beq 2f
1:
  ldrb r3, [r1]
  adds r1, r1, #1
  strb r3, [r0]
  adds r0, r0, #1
  subs r2, r2, #1
  bne 1b
2:
  bx lr
.size __aeabi_memcpy, .-__aeabi_memcpy

.section .text.__aeabi_memmove, "ax", %progbits
.align 2
.global __aeabi_memmove
.global __aeabi_memmove4
.global __aeabi_memmove8
.type __aeabi_memmove, %function
.thumb_func
__aeabi_memmove:
__aeabi_memmove4:
__aeabi_memmove8:
  cmp r2, #0
  beq 3f
  cmp r0, r1
  beq 3f
  blo 1f
  adds r3, r1, r2
  cmp r0, r3
  bhs 1f
  adds r0, r0, r2
  adds r1, r1, r2
2:
  subs r1, r1, #1
  subs r0, r0, #1
  ldrb r3, [r1]
  strb r3, [r0]
  subs r2, r2, #1
  bne 2b
  b 3f
1:
  ldrb r3, [r1]
  adds r1, r1, #1
  strb r3, [r0]
  adds r0, r0, #1
  subs r2, r2, #1
  bne 1b
3:
  bx lr
.size __aeabi_memmove, .-__aeabi_memmove

@ __aeabi_memset(dest, n, c). The count is in r1 and the byte is in r2.
.section .text.__aeabi_memset, "ax", %progbits
.align 2
.global __aeabi_memset
.global __aeabi_memset4
.global __aeabi_memset8
.type __aeabi_memset, %function
.thumb_func
__aeabi_memset:
__aeabi_memset4:
__aeabi_memset8:
  cmp r1, #0
  beq 2f
1:
  strb r2, [r0]
  adds r0, r0, #1
  subs r1, r1, #1
  bne 1b
2:
  bx lr
.size __aeabi_memset, .-__aeabi_memset

.section .text.__aeabi_memclr, "ax", %progbits
.align 2
.global __aeabi_memclr
.global __aeabi_memclr4
.global __aeabi_memclr8
.type __aeabi_memclr, %function
.thumb_func
__aeabi_memclr:
__aeabi_memclr4:
__aeabi_memclr8:
  movs r2, #0
  b __aeabi_memset
.size __aeabi_memclr, .-__aeabi_memclr

.section .note.GNU-stack, "", %progbits
