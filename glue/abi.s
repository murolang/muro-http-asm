.syntax unified
.cpu cortex-m0
.thumb

@ step(Conn, Ev) -> Conn. Hidden result pointer in r0. Conn is 26 words,
@ align 8, so after the hidden pointer the first two words travel in r2/r3
@ and the other 24 words plus the 14 Ev words travel on the stack.

.section .text.muro_call_step, "ax", %progbits
.align 2
.global muro_call_step
.type muro_call_step, %function
.thumb_func
muro_call_step:
  push {r4, r5, r6, lr}
  sub sp, #152
  mov r4, r0
  mov r5, r1
  mov r6, r2
  mov r0, sp
  mov r1, r4
  adds r1, r1, #8
  movs r2, #96
  bl memcpy
  mov r0, sp
  adds r0, r0, #96
  mov r1, r5
  movs r2, #56
  bl memcpy
  mov r0, r6
  ldr r2, [r4, #0]
  ldr r3, [r4, #4]
  bl step
  add sp, #152
  pop {r4, r5, r6, pc}
.size muro_call_step, .-muro_call_step

.section .text.muro_path_view, "ax", %progbits
.align 2
.global muro_path_view
.type muro_path_view, %function
.thumb_func
muro_path_view:
  push {r4, lr}
  mov r4, r2
  bl pathView
  str r0, [r4, #0]
  str r1, [r4, #4]
  pop {r4, pc}
.size muro_path_view, .-muro_path_view

.section .text.muro_method_view, "ax", %progbits
.align 2
.global muro_method_view
.type muro_method_view, %function
.thumb_func
muro_method_view:
  push {r4, lr}
  mov r4, r2
  bl methodView
  str r0, [r4, #0]
  str r1, [r4, #4]
  pop {r4, pc}
.size muro_method_view, .-muro_method_view

.section .note.GNU-stack, "", %progbits
