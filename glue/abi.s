.syntax unified
.cpu cortex-m0
.thumb

@ stepFact(St, fact, buf, max, n, owed, now, dl, idle) -> Out.
@ Out is 15 U64 words, so the hidden result pointer is r0.
@ St is 8 U64 words, align 8. After r0 the next free register is r1,
@ which is skipped so the first U64 starts on an even register:
@ phase travels in r2/r3 and the other 7 U64 words travel at
@ stack offsets 0..55. Then fact at 56, the slice (ptr, len) at 64,
@ and max, n, owed, now, dl, idle at 72, 80, 88, 96, 104, 112.
@ stepFact reloads every word of that area (caller offsets 0..116).
@ None of those 120 bytes is spare.
@
@ muro_call_step_fact(st, nums, buf, n, out)
@ st is 16 words. nums is fact, max, n, owed, now, dl, idle,
@ each a lo/hi pair (14 words). out receives the 30 words.
@ out is the fifth C argument. After push {r4, r5, r6, lr} it sits
@ at [sp, #16]. The outgoing area is 120 bytes, so that slot is at
@ [sp, #136] once sp has moved, past a Thumb-1 ldr immediate (124).
@ add r0, sp, #136 reaches it. r4, r5, and r6 hold st, nums, and buf
@ across the copies, so out is not kept in a saved register.

.section .text.muro_call_step_fact, "ax", %progbits
.align 2
.global muro_call_step_fact
.type muro_call_step_fact, %function
.thumb_func
muro_call_step_fact:
  push {r4, r5, r6, lr}
  mov r4, r0
  mov r5, r1
  mov r6, r2
  sub sp, #120
  str r3, [sp, #68]
  mov r0, sp
  mov r1, r4
  adds r1, r1, #8
  movs r2, #56
  bl memcpy
  mov r0, sp
  adds r0, r0, #56
  mov r1, r5
  movs r2, #8
  bl memcpy
  str r6, [sp, #64]
  mov r0, sp
  adds r0, r0, #72
  mov r1, r5
  adds r1, r1, #8
  movs r2, #48
  bl memcpy
  add r0, sp, #136
  ldr r0, [r0]
  ldr r2, [r4, #0]
  ldr r3, [r4, #4]
  bl stepFact
  add sp, #120
  pop {r4, r5, r6, pc}
.size muro_call_step_fact, .-muro_call_step_fact

@ hand(reqKeep, hclose, hbad, howe, href, hpull, hver, hhead, hfit,
@      hend, te, sawCL, cl) -> Out.
@ Hidden result pointer in r0. reqKeep is align 8, so it travels in
@ r2/r3. The other 12 U64 words travel at stack offsets 0..95.
@ The prologue of hand saves r2/r3 and reloads the first stack word
@ from caller offset 0.
@
@ muro_call_hand(in, out). in is those 13 U64 words, lo then hi.

.section .text.muro_call_hand, "ax", %progbits
.align 2
.global muro_call_hand
.type muro_call_hand, %function
.thumb_func
muro_call_hand:
  push {r4, r5, r6, lr}
  sub sp, #96
  mov r4, r0
  mov r5, r1
  mov r0, sp
  mov r1, r4
  adds r1, r1, #8
  movs r2, #96
  bl memcpy
  mov r0, r5
  ldr r2, [r4, #0]
  ldr r3, [r4, #4]
  bl hand
  add sp, #96
  pop {r4, r5, r6, pc}
.size muro_call_hand, .-muro_call_hand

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

@ versionView returns a slice in r0/r1. Same marshalling as pathView.

.section .text.muro_version_view, "ax", %progbits
.align 2
.global muro_version_view
.type muro_version_view, %function
.thumb_func
muro_version_view:
  push {r4, lr}
  mov r4, r2
  bl versionView
  str r0, [r4, #0]
  str r1, [r4, #4]
  pop {r4, pc}
.size muro_version_view, .-muro_version_view

@ headerName(slice, index) -> slice in r0/r1.
@ index is a U64, so it travels in r2/r3. The out pointer is the
@ fifth C argument, at caller stack offset 0, which is sp+8 after
@ the push.

.section .text.muro_header_name, "ax", %progbits
.align 2
.global muro_header_name
.type muro_header_name, %function
.thumb_func
muro_header_name:
  push {r4, lr}
  ldr r4, [sp, #8]
  bl headerName
  str r0, [r4, #0]
  str r1, [r4, #4]
  pop {r4, pc}
.size muro_header_name, .-muro_header_name

@ headerValue has the same shape as headerName.

.section .text.muro_header_value, "ax", %progbits
.align 2
.global muro_header_value
.type muro_header_value, %function
.thumb_func
muro_header_value:
  push {r4, lr}
  ldr r4, [sp, #8]
  bl headerValue
  str r0, [r4, #0]
  str r1, [r4, #4]
  pop {r4, pc}
.size muro_header_value, .-muro_header_value

.section .note.GNU-stack, "", %progbits
