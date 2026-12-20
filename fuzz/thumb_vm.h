#ifndef FUZZ_THUMB_VM_H
#define FUZZ_THUMB_VM_H

#include <stddef.h>
#include <stdint.h>

/* Minimal ARMv6-M (Cortex-M0) Thumb-1 + BL ELF runner for differential
   testing and fuzzing of the emitted core assembly.

   Memory map:
     [0x00000000, flash_len)           read-only code + rodata from ELF
     [0x20000000, 0x2000E000) (56 KiB) caller scratch / input / output RAM
     [0x2000E000, 0x20010000) ( 8 KiB) stack (matches board/mps2-an385/link.ld) */

#define THUMB_RAM_BASE   0x20000000u
#define THUMB_RAM_SIZE   (64u * 1024u)
#define THUMB_STACK_SIZE (8u * 1024u)
#define THUMB_STACK_LOW  (THUMB_RAM_BASE + THUMB_RAM_SIZE - THUMB_STACK_SIZE)
#define THUMB_STACK_TOP  (THUMB_RAM_BASE + THUMB_RAM_SIZE)
#define THUMB_ARENA_SIZE (THUMB_RAM_SIZE - THUMB_STACK_SIZE)

#define THUMB_OK          0
#define THUMB_TRAP        1  /* bkpt (e.g. muro_trap on buffer overflow) */
#define THUMB_FAULT_MEM   2  /* out-of-bounds or unaligned memory access */
#define THUMB_FAULT_INST  3  /* unsupported or illegal Thumb instruction */
#define THUMB_FAULT_STEPS 4  /* instruction budget exceeded */
#define THUMB_FAULT_STACK 5  /* stack pointer fell below 8 KiB reservation */

struct thumb_sym {
  char *name;
  uint32_t addr;
};

struct thumb_img {
  uint8_t *flash;
  uint32_t flash_size;
  struct thumb_sym *syms;
  size_t nsyms;
};

struct thumb_vm {
  const struct thumb_img *img;
  uint8_t ram[THUMB_RAM_SIZE];
  uint32_t r[16];
  uint8_t fl_n;
  uint8_t fl_z;
  uint8_t fl_c;
  uint8_t fl_v;
  uint32_t steps;
  uint32_t max_steps;
  uint32_t min_sp;
  uint32_t fault_pc;
  uint32_t fault_addr;
  uint16_t fault_insn;
  uint8_t trap_imm;
  uint8_t *cov_map;
  uint32_t cov_mask;
  uint32_t cov_prev;
};

/* Load an ARM little-endian ELF32 image with PT_LOAD segments at 0x0+
   and a .symtab/.strtab symbol table. Returns 0 on success, -1 on error. */
int thumb_img_load(struct thumb_img *img, const char *path);
void thumb_img_free(struct thumb_img *img);

/* Resolve a symbol name to its Thumb address (bit 0 cleared).
   Returns 0 if found, -1 if missing. */
int thumb_img_sym(const struct thumb_img *img, const char *name, uint32_t *addr_out);

/* Initialize a VM attached to img. Optionally attach a power-of-two
   coverage bitmap (cov_size must be 0 or a power of two). */
void thumb_vm_init(struct thumb_vm *vm, const struct thumb_img *img,
                   uint8_t *cov_map, uint32_t cov_size);

/* Reset registers and stack for a new call (RAM contents below the stack
   are preserved so the caller can populate input buffers first). */
void thumb_vm_reset_call(struct thumb_vm *vm, uint32_t entry_addr,
                         uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                         const uint32_t *stack_args, size_t n_stack_words);

/* Run until return sentinel, bkpt trap, fault, or max_steps.
   Returns THUMB_OK, THUMB_TRAP, or THUMB_FAULT_*. */
int thumb_vm_run(struct thumb_vm *vm);

/* Write helper for the caller RAM arena [THUMB_RAM_BASE, THUMB_STACK_LOW).
   Read helpers accept flash [0, flash_size) or the caller RAM arena. */
int thumb_vm_write(struct thumb_vm *vm, uint32_t addr, const void *src, size_t n);
int thumb_vm_read(const struct thumb_vm *vm, uint32_t addr, void *dst, size_t n);
const uint8_t *thumb_vm_ptr(const struct thumb_vm *vm, uint32_t addr, size_t n);

#endif
