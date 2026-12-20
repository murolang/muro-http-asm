#include "thumb_vm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ARMv6-M Thumb-1 + 32-bit BL interpreter and minimal ELF32 loader.
   Zero external dependencies; works on macOS and Linux and compiles
   cleanly under ASan/UBSan/libFuzzer. */

#define RET_SENTINEL 0xFFFFFFFEu
#define MAX_FLASH    (512u * 1024u)

/* Minimal ELF32 constants so we do not depend on <elf.h> (absent on macOS). */
#define EI_NIDENT  16
#define PT_LOAD    1u
#define SHT_SYMTAB 2u
#define EM_ARM     40u

static uint16_t rd16(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
         ((uint32_t)p[3] << 24);
}

static void wr16(uint8_t *p, uint16_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
}

static void wr32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static int sym_cmp(const void *a, const void *b) {
  const struct thumb_sym *sa = a;
  const struct thumb_sym *sb = b;
  return strcmp(sa->name, sb->name);
}

int thumb_img_load(struct thumb_img *img, const char *path) {
  FILE *fp;
  long fsize;
  uint8_t *buf = NULL;
  uint32_t phoff, shoff;
  uint16_t phentsize, phnum, shentsize, shnum;
  uint32_t max_end = 0;
  uint16_t i;

  memset(img, 0, sizeof *img);
  fp = fopen(path, "rb");
  if (!fp) {
    return -1;
  }
  if (fseek(fp, 0, SEEK_END) != 0) {
    fclose(fp);
    return -1;
  }
  fsize = ftell(fp);
  if (fsize < 52 || fsize > 16 * 1024 * 1024 || fseek(fp, 0, SEEK_SET) != 0) {
    fclose(fp);
    return -1;
  }
  buf = malloc((size_t)fsize);
  if (!buf) {
    fclose(fp);
    return -1;
  }
  if (fread(buf, 1, (size_t)fsize, fp) != (size_t)fsize) {
    free(buf);
    fclose(fp);
    return -1;
  }
  fclose(fp);

  /* Validate ELF32 little-endian ARM header. */
  if (buf[0] != 0x7fu || buf[1] != 'E' || buf[2] != 'L' || buf[3] != 'F' ||
      buf[4] != 1u || buf[5] != 1u || rd16(buf + 18) != EM_ARM) {
    free(buf);
    return -1;
  }

  phoff = rd32(buf + 28);
  shoff = rd32(buf + 32);
  phentsize = rd16(buf + 42);
  phnum = rd16(buf + 44);
  shentsize = rd16(buf + 46);
  shnum = rd16(buf + 48);

  if (phentsize < 32 || (uint64_t)phoff + (uint64_t)phentsize * phnum > (uint64_t)fsize) {
    free(buf);
    return -1;
  }
  for (i = 0; i < phnum; i++) {
    const uint8_t *ph = buf + phoff + (size_t)i * phentsize;
    uint32_t ptype = rd32(ph + 0);
    uint32_t poff = rd32(ph + 4);
    uint32_t pvaddr = rd32(ph + 8);
    uint32_t pfilesz = rd32(ph + 16);
    uint32_t pmemsz = rd32(ph + 20);
    if (ptype != PT_LOAD || pmemsz == 0) {
      continue;
    }
    if ((uint64_t)poff + pfilesz > (uint64_t)fsize ||
        (uint64_t)pvaddr + pmemsz > MAX_FLASH || pfilesz > pmemsz) {
      free(buf);
      return -1;
    }
    if (pvaddr + pmemsz > max_end) {
      max_end = pvaddr + pmemsz;
    }
  }
  if (max_end == 0) {
    free(buf);
    return -1;
  }
  max_end = (max_end + 3u) & ~3u;
  img->flash = calloc(1, max_end);
  if (!img->flash) {
    free(buf);
    return -1;
  }
  img->flash_size = max_end;

  for (i = 0; i < phnum; i++) {
    const uint8_t *ph = buf + phoff + (size_t)i * phentsize;
    uint32_t ptype = rd32(ph + 0);
    uint32_t poff = rd32(ph + 4);
    uint32_t pvaddr = rd32(ph + 8);
    uint32_t pfilesz = rd32(ph + 16);
    if (ptype != PT_LOAD || pfilesz == 0) {
      continue;
    }
    memcpy(img->flash + pvaddr, buf + poff, pfilesz);
  }

  /* Parse .symtab for symbol lookup. */
  if (shnum > 0 && shentsize >= 40 &&
      (uint64_t)shoff + (uint64_t)shentsize * shnum <= (uint64_t)fsize) {
    for (i = 0; i < shnum; i++) {
      const uint8_t *sh = buf + shoff + (size_t)i * shentsize;
      uint32_t shtype = rd32(sh + 4);
      uint32_t sym_off, sym_sz, sym_ent, str_idx;
      const uint8_t *str_sh;
      uint32_t str_off, str_sz;
      size_t count, k, kept = 0;

      if (shtype != SHT_SYMTAB) {
        continue;
      }
      sym_off = rd32(sh + 16);
      sym_sz = rd32(sh + 20);
      str_idx = rd32(sh + 24);
      sym_ent = rd32(sh + 36);
      if (sym_ent < 16 || str_idx >= shnum ||
          (uint64_t)sym_off + sym_sz > (uint64_t)fsize) {
        break;
      }
      str_sh = buf + shoff + (size_t)str_idx * shentsize;
      str_off = rd32(str_sh + 16);
      str_sz = rd32(str_sh + 20);
      if ((uint64_t)str_off + str_sz > (uint64_t)fsize) {
        break;
      }
      count = sym_sz / sym_ent;
      img->syms = calloc(count, sizeof *img->syms);
      if (!img->syms) {
        free(buf);
        thumb_img_free(img);
        return -1;
      }
      for (k = 0; k < count; k++) {
        const uint8_t *sym = buf + sym_off + k * sym_ent;
        uint32_t st_name = rd32(sym + 0);
        uint32_t st_value = rd32(sym + 4);
        uint8_t st_info = sym[12];
        uint16_t st_shndx = rd16(sym + 14);
        const char *name;
        size_t nlen;
        if (st_name == 0 || st_name >= str_sz || st_shndx == 0) {
          continue;
        }
        /* Keep global/weak functions and objects (skip local .L labels). */
        if ((st_info >> 4) == 0u) {
          continue;
        }
        name = (const char *)(buf + str_off + st_name);
        {
          size_t max_len = (size_t)(str_sz - st_name);
          const void *nul = memchr(name, '\0', max_len);
          nlen = nul ? (size_t)((const char *)nul - name) : max_len;
          if (nlen == 0 || nlen >= max_len) {
            continue;
          }
        }
        img->syms[kept].name = malloc(nlen + 1);
        if (!img->syms[kept].name) {
          free(buf);
          thumb_img_free(img);
          return -1;
        }
        memcpy(img->syms[kept].name, name, nlen + 1);
        img->syms[kept].addr = st_value & ~1u;
        kept++;
      }
      img->nsyms = kept;
      qsort(img->syms, img->nsyms, sizeof *img->syms, sym_cmp);
      break;
    }
  }

  free(buf);
  return 0;
}

void thumb_img_free(struct thumb_img *img) {
  size_t i;
  if (!img) {
    return;
  }
  free(img->flash);
  for (i = 0; i < img->nsyms; i++) {
    free(img->syms[i].name);
  }
  free(img->syms);
  memset(img, 0, sizeof *img);
}

int thumb_img_sym(const struct thumb_img *img, const char *name, uint32_t *addr_out) {
  size_t lo = 0, hi = img->nsyms;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int cmp = strcmp(img->syms[mid].name, name);
    if (cmp == 0) {
      *addr_out = img->syms[mid].addr;
      return 0;
    }
    if (cmp < 0) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return -1;
}

void thumb_vm_init(struct thumb_vm *vm, const struct thumb_img *img,
                   uint8_t *cov_map, uint32_t cov_size) {
  memset(vm, 0, sizeof *vm);
  vm->img = img;
  vm->max_steps = 100000000u;
  vm->min_sp = THUMB_STACK_TOP;
  if (cov_map && cov_size > 0 && (cov_size & (cov_size - 1u)) == 0) {
    vm->cov_map = cov_map;
    vm->cov_mask = cov_size - 1u;
  }
}

int thumb_vm_write(struct thumb_vm *vm, uint32_t addr, const void *src, size_t n) {
  if (addr < THUMB_RAM_BASE || addr > THUMB_STACK_LOW ||
      n > (size_t)(THUMB_STACK_LOW - addr)) {
    return -1;
  }
  if (n > 0) {
    memcpy(vm->ram + (addr - THUMB_RAM_BASE), src, n);
  }
  return 0;
}

int thumb_vm_read(const struct thumb_vm *vm, uint32_t addr, void *dst, size_t n) {
  if (addr < vm->img->flash_size && n <= (size_t)(vm->img->flash_size - addr)) {
    if (n > 0) {
      memcpy(dst, vm->img->flash + addr, n);
    }
    return 0;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_STACK_LOW &&
      n <= (size_t)(THUMB_STACK_LOW - addr)) {
    if (n > 0) {
      memcpy(dst, vm->ram + (addr - THUMB_RAM_BASE), n);
    }
    return 0;
  }
  return -1;
}

const uint8_t *thumb_vm_ptr(const struct thumb_vm *vm, uint32_t addr, size_t n) {
  if (addr < vm->img->flash_size && n <= (size_t)(vm->img->flash_size - addr)) {
    return vm->img->flash + addr;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_STACK_LOW &&
      n <= (size_t)(THUMB_STACK_LOW - addr)) {
    return vm->ram + (addr - THUMB_RAM_BASE);
  }
  return NULL;
}

void thumb_vm_reset_call(struct thumb_vm *vm, uint32_t entry_addr,
                         uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                         const uint32_t *stack_args, size_t n_stack_words) {
  uint32_t sp;
  size_t i;
  memset(vm->r, 0, sizeof vm->r);
  vm->fl_n = 0;
  vm->fl_z = 0;
  vm->fl_c = 0;
  vm->fl_v = 0;
  vm->steps = 0;
  vm->fault_pc = 0;
  vm->fault_addr = 0;
  vm->fault_insn = 0;
  vm->trap_imm = 0;
  vm->cov_prev = 0;

  /* Keep outgoing SP 8-byte aligned per AAPCS. */
  sp = THUMB_STACK_TOP - (uint32_t)(((n_stack_words + 1u) & ~1u) * 4u);
  for (i = 0; i < n_stack_words; i++) {
    wr32(vm->ram + (sp - THUMB_RAM_BASE) + i * 4u, stack_args[i]);
  }
  vm->r[0] = r0;
  vm->r[1] = r1;
  vm->r[2] = r2;
  vm->r[3] = r3;
  vm->r[13] = sp;
  vm->r[14] = RET_SENTINEL | 1u;
  vm->r[15] = entry_addr & ~1u;
  if (sp < vm->min_sp) {
    vm->min_sp = sp;
  }
}

static inline void cov_edge(struct thumb_vm *vm, uint32_t pc) {
  if (vm->cov_map) {
    uint32_t h = (pc >> 1) ^ (pc >> 9);
    uint32_t idx = (vm->cov_prev ^ h) & vm->cov_mask;
    if (vm->cov_map[idx] != 255u) {
      vm->cov_map[idx]++;
    }
    vm->cov_prev = (h >> 1) & vm->cov_mask;
  }
}

static inline void set_nz(struct thumb_vm *vm, uint32_t v) {
  vm->fl_n = (uint8_t)(v >> 31);
  vm->fl_z = (uint8_t)(v == 0u);
}

static inline uint32_t adc_flags(struct thumb_vm *vm, uint32_t a, uint32_t b, uint32_t cin) {
  uint64_t usum = (uint64_t)a + (uint64_t)b + (uint64_t)cin;
  int64_t ssum = (int64_t)(int32_t)a + (int64_t)(int32_t)b + (int64_t)cin;
  uint32_t r = (uint32_t)usum;
  vm->fl_n = (uint8_t)(r >> 31);
  vm->fl_z = (uint8_t)(r == 0u);
  vm->fl_c = (uint8_t)(usum >> 32);
  vm->fl_v = (uint8_t)(ssum != (int64_t)(int32_t)r);
  return r;
}

static inline int mem_r32(struct thumb_vm *vm, uint32_t addr, uint32_t *out) {
  if ((addr & 3u) != 0u) {
    vm->fault_addr = addr;
    return -1;
  }
  if (addr <= vm->img->flash_size - 4u && vm->img->flash_size >= 4u) {
    *out = rd32(vm->img->flash + addr);
    return 0;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_RAM_BASE + THUMB_RAM_SIZE - 4u) {
    *out = rd32(vm->ram + (addr - THUMB_RAM_BASE));
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int mem_w32(struct thumb_vm *vm, uint32_t addr, uint32_t v) {
  if ((addr & 3u) != 0u) {
    vm->fault_addr = addr;
    return -1;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_RAM_BASE + THUMB_RAM_SIZE - 4u) {
    wr32(vm->ram + (addr - THUMB_RAM_BASE), v);
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int mem_r16(struct thumb_vm *vm, uint32_t addr, uint16_t *out) {
  if ((addr & 1u) != 0u) {
    vm->fault_addr = addr;
    return -1;
  }
  if (addr <= vm->img->flash_size - 2u && vm->img->flash_size >= 2u) {
    *out = rd16(vm->img->flash + addr);
    return 0;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_RAM_BASE + THUMB_RAM_SIZE - 2u) {
    *out = rd16(vm->ram + (addr - THUMB_RAM_BASE));
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int mem_w16(struct thumb_vm *vm, uint32_t addr, uint16_t v) {
  if ((addr & 1u) != 0u) {
    vm->fault_addr = addr;
    return -1;
  }
  if (addr >= THUMB_RAM_BASE && addr <= THUMB_RAM_BASE + THUMB_RAM_SIZE - 2u) {
    wr16(vm->ram + (addr - THUMB_RAM_BASE), v);
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int mem_r8(struct thumb_vm *vm, uint32_t addr, uint8_t *out) {
  if (addr < vm->img->flash_size) {
    *out = vm->img->flash[addr];
    return 0;
  }
  if (addr >= THUMB_RAM_BASE && addr < THUMB_RAM_BASE + THUMB_RAM_SIZE) {
    *out = vm->ram[addr - THUMB_RAM_BASE];
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int mem_w8(struct thumb_vm *vm, uint32_t addr, uint8_t v) {
  if (addr >= THUMB_RAM_BASE && addr < THUMB_RAM_BASE + THUMB_RAM_SIZE) {
    vm->ram[addr - THUMB_RAM_BASE] = v;
    return 0;
  }
  vm->fault_addr = addr;
  return -1;
}

static inline int cond_passed(const struct thumb_vm *vm, uint32_t cond) {
  switch (cond) {
  case 0x0: return vm->fl_z != 0;
  case 0x1: return vm->fl_z == 0;
  case 0x2: return vm->fl_c != 0;
  case 0x3: return vm->fl_c == 0;
  case 0x4: return vm->fl_n != 0;
  case 0x5: return vm->fl_n == 0;
  case 0x6: return vm->fl_v != 0;
  case 0x7: return vm->fl_v == 0;
  case 0x8: return vm->fl_c != 0 && vm->fl_z == 0;
  case 0x9: return vm->fl_c == 0 || vm->fl_z != 0;
  case 0xA: return vm->fl_n == vm->fl_v;
  case 0xB: return vm->fl_n != vm->fl_v;
  case 0xC: return vm->fl_z == 0 && vm->fl_n == vm->fl_v;
  case 0xD: return vm->fl_z != 0 || vm->fl_n != vm->fl_v;
  default:  return 0;
  }
}

static inline int32_t sext(uint32_t v, unsigned bits) {
  uint32_t m = 1u << (bits - 1u);
  return (int32_t)((v ^ m) - m);
}

static inline int set_sp(struct thumb_vm *vm, uint32_t new_sp, uint32_t pc, uint16_t insn) {
  new_sp &= ~3u;
  vm->r[13] = new_sp;
  if (new_sp < vm->min_sp) {
    vm->min_sp = new_sp;
  }
  if (new_sp < THUMB_STACK_LOW || new_sp > THUMB_STACK_TOP) {
    vm->fault_pc = pc;
    vm->fault_addr = new_sp;
    vm->fault_insn = insn;
    return -1;
  }
  return 0;
}

int thumb_vm_run(struct thumb_vm *vm) {
  const uint8_t *flash = vm->img->flash;
  const uint32_t flash_size = vm->img->flash_size;

  for (;;) {
    uint32_t pc = vm->r[15];
    uint16_t insn;
    uint32_t next_pc;

    if (pc == RET_SENTINEL) {
      return THUMB_OK;
    }
    if (vm->steps >= vm->max_steps) {
      vm->fault_pc = pc;
      return THUMB_FAULT_STEPS;
    }
    if ((pc & 1u) != 0u || pc + 2u > flash_size) {
      vm->fault_pc = pc;
      vm->fault_addr = pc;
      return THUMB_FAULT_MEM;
    }
    vm->steps++;
    insn = rd16(flash + pc);
    next_pc = pc + 2u;

    /* 32-bit Thumb instruction (ARMv6-M: BL, MSR, MRS, DSB/DMB/ISB). */
    if ((insn & 0xF800u) == 0xF000u) {
      uint16_t hw2;
      if (pc + 4u > flash_size) {
        vm->fault_pc = pc;
        vm->fault_addr = pc + 2u;
        return THUMB_FAULT_MEM;
      }
      hw2 = rd16(flash + pc + 2u);
      /* BL: hw1 = 11110 S imm10, hw2 = 11 J1 1 J2 imm11 */
      if ((hw2 & 0xD000u) == 0xD000u) {
        uint32_t s = (insn >> 10) & 1u;
        uint32_t imm10 = insn & 0x3FFu;
        uint32_t j1 = (hw2 >> 13) & 1u;
        uint32_t j2 = (hw2 >> 11) & 1u;
        uint32_t imm11 = hw2 & 0x7FFu;
        uint32_t i1 = (~(j1 ^ s)) & 1u;
        uint32_t i2 = (~(j2 ^ s)) & 1u;
        uint32_t raw = (s << 24) | (i1 << 23) | (i2 << 22) | (imm10 << 12) | (imm11 << 1);
        int32_t off = sext(raw, 25);
        vm->r[14] = (pc + 4u) | 1u;
        vm->r[15] = (uint32_t)((int32_t)(pc + 4u) + off);
        cov_edge(vm, vm->r[15]);
        continue;
      }
      vm->fault_pc = pc;
      vm->fault_insn = insn;
      return THUMB_FAULT_INST;
    }

    switch (insn >> 12) {
    case 0x0:
    case 0x1: {
      uint32_t op = (insn >> 11) & 3u;
      uint32_t rd = insn & 7u;
      uint32_t rm = (insn >> 3) & 7u;
      uint32_t imm5 = (insn >> 6) & 31u;
      if (op == 0u) { /* LSLS Rd, Rm, #imm5 (imm5==0 is MOVS Rd, Rm) */
        uint32_t v = vm->r[rm];
        if (imm5 != 0u) {
          vm->fl_c = (uint8_t)((v >> (32u - imm5)) & 1u);
          v <<= imm5;
        }
        vm->r[rd] = v;
        set_nz(vm, v);
      } else if (op == 1u) { /* LSRS Rd, Rm, #imm5 */
        uint32_t v = vm->r[rm];
        if (imm5 == 0u) {
          vm->fl_c = (uint8_t)(v >> 31);
          v = 0u;
        } else {
          vm->fl_c = (uint8_t)((v >> (imm5 - 1u)) & 1u);
          v >>= imm5;
        }
        vm->r[rd] = v;
        set_nz(vm, v);
      } else if (op == 2u) { /* ASRS Rd, Rm, #imm5 */
        uint32_t v = vm->r[rm];
        if (imm5 == 0u) {
          vm->fl_c = (uint8_t)(v >> 31);
          v = vm->fl_c ? 0xFFFFFFFFu : 0u;
        } else {
          vm->fl_c = (uint8_t)((v >> (imm5 - 1u)) & 1u);
          v = (uint32_t)((int32_t)v >> imm5);
        }
        vm->r[rd] = v;
        set_nz(vm, v);
      } else { /* ADD/SUB register or imm3 */
        uint32_t subop = (insn >> 9) & 3u;
        uint32_t rn = rm;
        uint32_t rhs = (insn >> 6) & 7u;
        if (subop == 0u) {
          vm->r[rd] = adc_flags(vm, vm->r[rn], vm->r[rhs], 0u);
        } else if (subop == 1u) {
          vm->r[rd] = adc_flags(vm, vm->r[rn], ~vm->r[rhs], 1u);
        } else if (subop == 2u) {
          vm->r[rd] = adc_flags(vm, vm->r[rn], rhs, 0u);
        } else {
          vm->r[rd] = adc_flags(vm, vm->r[rn], ~rhs, 1u);
        }
      }
      break;
    }

    case 0x2:
    case 0x3: {
      uint32_t op = (insn >> 11) & 3u;
      uint32_t rd = (insn >> 8) & 7u;
      uint32_t imm8 = insn & 0xFFu;
      if (op == 0u) { /* MOVS Rd, #imm8 */
        vm->r[rd] = imm8;
        set_nz(vm, imm8);
      } else if (op == 1u) { /* CMP Rn, #imm8 */
        (void)adc_flags(vm, vm->r[rd], ~imm8, 1u);
      } else if (op == 2u) { /* ADDS Rdn, #imm8 */
        vm->r[rd] = adc_flags(vm, vm->r[rd], imm8, 0u);
      } else { /* SUBS Rdn, #imm8 */
        vm->r[rd] = adc_flags(vm, vm->r[rd], ~imm8, 1u);
      }
      break;
    }

    case 0x4: {
      if ((insn & 0xFC00u) == 0x4000u) { /* Data-processing (register) */
        uint32_t op = (insn >> 6) & 15u;
        uint32_t rd = insn & 7u;
        uint32_t rm = (insn >> 3) & 7u;
        uint32_t a = vm->r[rd];
        uint32_t b = vm->r[rm];
        switch (op) {
        case 0x0: vm->r[rd] = a & b; set_nz(vm, vm->r[rd]); break;                  /* ANDS */
        case 0x1: vm->r[rd] = a ^ b; set_nz(vm, vm->r[rd]); break;                  /* EORS */
        case 0x2: {                                                                 /* LSLS */
          uint32_t sh = b & 0xFFu;
          if (sh == 0u) {
            /* C unchanged */
          } else if (sh < 32u) {
            vm->fl_c = (uint8_t)((a >> (32u - sh)) & 1u);
            a <<= sh;
          } else if (sh == 32u) {
            vm->fl_c = (uint8_t)(a & 1u);
            a = 0u;
          } else {
            vm->fl_c = 0u;
            a = 0u;
          }
          vm->r[rd] = a;
          set_nz(vm, a);
          break;
        }
        case 0x3: {                                                                 /* LSRS */
          uint32_t sh = b & 0xFFu;
          if (sh == 0u) {
            /* C unchanged */
          } else if (sh < 32u) {
            vm->fl_c = (uint8_t)((a >> (sh - 1u)) & 1u);
            a >>= sh;
          } else if (sh == 32u) {
            vm->fl_c = (uint8_t)(a >> 31);
            a = 0u;
          } else {
            vm->fl_c = 0u;
            a = 0u;
          }
          vm->r[rd] = a;
          set_nz(vm, a);
          break;
        }
        case 0x4: {                                                                 /* ASRS */
          uint32_t sh = b & 0xFFu;
          if (sh == 0u) {
            /* C unchanged */
          } else if (sh < 32u) {
            vm->fl_c = (uint8_t)((a >> (sh - 1u)) & 1u);
            a = (uint32_t)((int32_t)a >> sh);
          } else {
            vm->fl_c = (uint8_t)(a >> 31);
            a = vm->fl_c ? 0xFFFFFFFFu : 0u;
          }
          vm->r[rd] = a;
          set_nz(vm, a);
          break;
        }
        case 0x5: vm->r[rd] = adc_flags(vm, a, b, vm->fl_c); break;                 /* ADCS */
        case 0x6: vm->r[rd] = adc_flags(vm, a, ~b, vm->fl_c); break;                /* SBCS */
        case 0x7: {                                                                 /* RORS */
          uint32_t sh = b & 0xFFu;
          if (sh != 0u) {
            uint32_t sh5 = sh & 31u;
            if (sh5 == 0u) {
              vm->fl_c = (uint8_t)(a >> 31);
            } else {
              a = (a >> sh5) | (a << (32u - sh5));
              vm->fl_c = (uint8_t)(a >> 31);
            }
          }
          vm->r[rd] = a;
          set_nz(vm, a);
          break;
        }
        case 0x8: set_nz(vm, a & b); break;                                         /* TST */
        case 0x9: vm->r[rd] = adc_flags(vm, 0u, ~b, 1u); break;                     /* RSBS/NEGS */
        case 0xA: (void)adc_flags(vm, a, ~b, 1u); break;                            /* CMP */
        case 0xB: (void)adc_flags(vm, a, b, 0u); break;                             /* CMN */
        case 0xC: vm->r[rd] = a | b; set_nz(vm, vm->r[rd]); break;                  /* ORRS */
        case 0xD: vm->r[rd] = a * b; set_nz(vm, vm->r[rd]); break;                  /* MULS */
        case 0xE: vm->r[rd] = a & ~b; set_nz(vm, vm->r[rd]); break;                 /* BICS */
        case 0xF: vm->r[rd] = ~b; set_nz(vm, vm->r[rd]); break;                     /* MVNS */
        }
      } else if ((insn & 0xFC00u) == 0x4400u) { /* Special data / BX / BLX */
        uint32_t op = (insn >> 8) & 3u;
        uint32_t dn = (insn >> 7) & 1u;
        uint32_t rm = (insn >> 3) & 15u;
        uint32_t rd = (dn << 3) | (insn & 7u);
        uint32_t vm_rm = (rm == 15u) ? (pc + 4u) : vm->r[rm];
        uint32_t vm_rd = (rd == 15u) ? (pc + 4u) : vm->r[rd];
        if (op == 0u) { /* ADD Rd, Rm */
          uint32_t res = vm_rd + vm_rm;
          if (rd == 15u) {
            next_pc = res & ~1u;
            cov_edge(vm, next_pc);
          } else if (rd == 13u) {
            if (set_sp(vm, res, pc, insn) != 0) {
              return THUMB_FAULT_STACK;
            }
          } else {
            vm->r[rd] = res;
          }
        } else if (op == 1u) { /* CMP Rn, Rm */
          (void)adc_flags(vm, vm_rd, ~vm_rm, 1u);
        } else if (op == 2u) { /* MOV Rd, Rm */
          if (rd == 15u) {
            next_pc = vm_rm & ~1u;
            cov_edge(vm, next_pc);
          } else if (rd == 13u) {
            if (set_sp(vm, vm_rm, pc, insn) != 0) {
              return THUMB_FAULT_STACK;
            }
          } else {
            vm->r[rd] = vm_rm;
          }
        } else { /* BX / BLX */
          if (dn == 1u) { /* BLX Rm */
            vm->r[14] = (pc + 2u) | 1u;
          }
          if ((vm_rm & 1u) == 0u) {
            vm->fault_addr = vm_rm;
            goto inst_fault;
          }
          next_pc = vm_rm & ~1u;
          cov_edge(vm, next_pc);
        }
      } else { /* LDR Rt, [PC, #imm8*4] */
        uint32_t rt = (insn >> 8) & 7u;
        uint32_t imm8 = insn & 0xFFu;
        uint32_t addr = ((pc + 4u) & ~3u) + (imm8 << 2);
        if (mem_r32(vm, addr, &vm->r[rt]) != 0) {
          vm->fault_pc = pc;
          return THUMB_FAULT_MEM;
        }
      }
      break;
    }

    case 0x5: { /* Load/store register offset */
      uint32_t op = (insn >> 9) & 7u;
      uint32_t rm = (insn >> 6) & 7u;
      uint32_t rn = (insn >> 3) & 7u;
      uint32_t rt = insn & 7u;
      uint32_t addr = vm->r[rn] + vm->r[rm];
      uint32_t w;
      uint16_t h;
      uint8_t b;
      switch (op) {
      case 0u: if (mem_w32(vm, addr, vm->r[rt]) != 0) goto mem_fault; break;
      case 1u: if (mem_w16(vm, addr, (uint16_t)vm->r[rt]) != 0) goto mem_fault; break;
      case 2u: if (mem_w8(vm, addr, (uint8_t)vm->r[rt]) != 0) goto mem_fault; break;
      case 3u: if (mem_r8(vm, addr, &b) != 0) goto mem_fault; vm->r[rt] = (uint32_t)(int32_t)(int8_t)b; break;
      case 4u: if (mem_r32(vm, addr, &w) != 0) goto mem_fault; vm->r[rt] = w; break;
      case 5u: if (mem_r16(vm, addr, &h) != 0) goto mem_fault; vm->r[rt] = h; break;
      case 6u: if (mem_r8(vm, addr, &b) != 0) goto mem_fault; vm->r[rt] = b; break;
      case 7u: if (mem_r16(vm, addr, &h) != 0) goto mem_fault; vm->r[rt] = (uint32_t)(int32_t)(int16_t)h; break;
      }
      break;
    }

    case 0x6: { /* STR/LDR imm5*4 */
      uint32_t imm5 = (insn >> 6) & 31u;
      uint32_t rn = (insn >> 3) & 7u;
      uint32_t rt = insn & 7u;
      uint32_t addr = vm->r[rn] + (imm5 << 2);
      if ((insn & 0x0800u) == 0u) {
        if (mem_w32(vm, addr, vm->r[rt]) != 0) goto mem_fault;
      } else {
        if (mem_r32(vm, addr, &vm->r[rt]) != 0) goto mem_fault;
      }
      break;
    }

    case 0x7: { /* STRB/LDRB imm5 */
      uint32_t imm5 = (insn >> 6) & 31u;
      uint32_t rn = (insn >> 3) & 7u;
      uint32_t rt = insn & 7u;
      uint32_t addr = vm->r[rn] + imm5;
      uint8_t b;
      if ((insn & 0x0800u) == 0u) {
        if (mem_w8(vm, addr, (uint8_t)vm->r[rt]) != 0) goto mem_fault;
      } else {
        if (mem_r8(vm, addr, &b) != 0) goto mem_fault;
        vm->r[rt] = b;
      }
      break;
    }

    case 0x8: { /* STRH/LDRH imm5*2 */
      uint32_t imm5 = (insn >> 6) & 31u;
      uint32_t rn = (insn >> 3) & 7u;
      uint32_t rt = insn & 7u;
      uint32_t addr = vm->r[rn] + (imm5 << 1);
      uint16_t h;
      if ((insn & 0x0800u) == 0u) {
        if (mem_w16(vm, addr, (uint16_t)vm->r[rt]) != 0) goto mem_fault;
      } else {
        if (mem_r16(vm, addr, &h) != 0) goto mem_fault;
        vm->r[rt] = h;
      }
      break;
    }

    case 0x9: { /* STR/LDR SP-relative imm8*4 */
      uint32_t rt = (insn >> 8) & 7u;
      uint32_t imm8 = insn & 0xFFu;
      uint32_t addr = vm->r[13] + (imm8 << 2);
      if ((insn & 0x0800u) == 0u) {
        if (mem_w32(vm, addr, vm->r[rt]) != 0) goto mem_fault;
      } else {
        if (mem_r32(vm, addr, &vm->r[rt]) != 0) goto mem_fault;
      }
      break;
    }

    case 0xA: { /* ADR / ADD Rd, SP, #imm8*4 */
      uint32_t rd = (insn >> 8) & 7u;
      uint32_t imm8 = insn & 0xFFu;
      if ((insn & 0x0800u) == 0u) {
        vm->r[rd] = ((pc + 4u) & ~3u) + (imm8 << 2);
      } else {
        vm->r[rd] = vm->r[13] + (imm8 << 2);
      }
      break;
    }

    case 0xB: { /* Miscellaneous 16-bit instructions */
      if ((insn & 0xFF00u) == 0xB000u) { /* ADD/SUB SP, #imm7*4 */
        uint32_t imm = (insn & 0x7Fu) << 2;
        uint32_t new_sp = ((insn & 0x0080u) == 0u) ? (vm->r[13] + imm) : (vm->r[13] - imm);
        if (set_sp(vm, new_sp, pc, insn) != 0) {
          return THUMB_FAULT_STACK;
        }
      } else if ((insn & 0xFF00u) == 0xB200u) { /* SXTH/SXTB/UXTH/UXTB */
        uint32_t op = (insn >> 6) & 3u;
        uint32_t rm = (insn >> 3) & 7u;
        uint32_t rd = insn & 7u;
        uint32_t v = vm->r[rm];
        if (op == 0u) vm->r[rd] = (uint32_t)(int32_t)(int16_t)(uint16_t)v;
        else if (op == 1u) vm->r[rd] = (uint32_t)(int32_t)(int8_t)(uint8_t)v;
        else if (op == 2u) vm->r[rd] = v & 0xFFFFu;
        else vm->r[rd] = v & 0xFFu;
      } else if ((insn & 0xFE00u) == 0xB400u) { /* PUSH */
        uint32_t mask = insn & 0xFFu;
        uint32_t m = (insn >> 8) & 1u;
        uint32_t cnt = m;
        uint32_t reg, addr;
        for (reg = 0; reg < 8u; reg++) {
          cnt += (mask >> reg) & 1u;
        }
        addr = vm->r[13] - cnt * 4u;
        if (set_sp(vm, addr, pc, insn) != 0) {
          return THUMB_FAULT_STACK;
        }
        for (reg = 0; reg < 8u; reg++) {
          if ((mask >> reg) & 1u) {
            if (mem_w32(vm, addr, vm->r[reg]) != 0) goto mem_fault;
            addr += 4u;
          }
        }
        if (m) {
          if (mem_w32(vm, addr, vm->r[14]) != 0) goto mem_fault;
        }
      } else if ((insn & 0xFE00u) == 0xBC00u) { /* POP */
        uint32_t mask = insn & 0xFFu;
        uint32_t p = (insn >> 8) & 1u;
        uint32_t addr = vm->r[13];
        uint32_t reg;
        for (reg = 0; reg < 8u; reg++) {
          if ((mask >> reg) & 1u) {
            if (mem_r32(vm, addr, &vm->r[reg]) != 0) goto mem_fault;
            addr += 4u;
          }
        }
        if (p) {
          uint32_t target;
          if (mem_r32(vm, addr, &target) != 0) goto mem_fault;
          addr += 4u;
          if ((target & 1u) == 0u) {
            vm->fault_addr = target;
            goto inst_fault;
          }
          next_pc = target & ~1u;
          cov_edge(vm, next_pc);
        }
        if (set_sp(vm, addr, pc, insn) != 0) {
          return THUMB_FAULT_STACK;
        }
      } else if ((insn & 0xFF00u) == 0xBA00u) { /* REV/REV16/REVSH */
        uint32_t op = (insn >> 6) & 3u;
        uint32_t rm = (insn >> 3) & 7u;
        uint32_t rd = insn & 7u;
        uint32_t v = vm->r[rm];
        if (op == 0u) {
          vm->r[rd] = ((v & 0xFFu) << 24) | ((v & 0xFF00u) << 8) |
                      ((v >> 8) & 0xFF00u) | ((v >> 24) & 0xFFu);
        } else if (op == 1u) {
          vm->r[rd] = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
        } else if (op == 3u) {
          uint16_t lo = (uint16_t)(((v & 0xFFu) << 8) | ((v >> 8) & 0xFFu));
          vm->r[rd] = (uint32_t)(int32_t)(int16_t)lo;
        } else {
          goto inst_fault;
        }
      } else if ((insn & 0xFF00u) == 0xBE00u) { /* BKPT */
        vm->fault_pc = pc;
        vm->trap_imm = (uint8_t)(insn & 0xFFu);
        return THUMB_TRAP;
      } else if (insn == 0xBF00u) { /* NOP */
        /* no-op */
      } else {
        goto inst_fault;
      }
      break;
    }

    case 0xC: { /* STM / LDM */
      uint32_t rn = (insn >> 8) & 7u;
      uint32_t mask = insn & 0xFFu;
      uint32_t addr = vm->r[rn];
      uint32_t reg;
      if ((insn & 0x0800u) == 0u) { /* STM */
        for (reg = 0; reg < 8u; reg++) {
          if ((mask >> reg) & 1u) {
            if (mem_w32(vm, addr, vm->r[reg]) != 0) goto mem_fault;
            addr += 4u;
          }
        }
        vm->r[rn] = addr;
      } else { /* LDM */
        int wb = ((mask >> rn) & 1u) == 0u;
        for (reg = 0; reg < 8u; reg++) {
          if ((mask >> reg) & 1u) {
            if (mem_r32(vm, addr, &vm->r[reg]) != 0) goto mem_fault;
            addr += 4u;
          }
        }
        if (wb) {
          vm->r[rn] = addr;
        }
      }
      break;
    }

    case 0xD: { /* Conditional branch */
      uint32_t cond = (insn >> 8) & 15u;
      if (cond >= 14u) {
        goto inst_fault;
      }
      if (cond_passed(vm, cond)) {
        int32_t off = sext((insn & 0xFFu) << 1, 9);
        next_pc = (uint32_t)((int32_t)(pc + 4u) + off);
      }
      cov_edge(vm, next_pc);
      break;
    }

    case 0xE: { /* Unconditional branch B imm11 */
      if ((insn & 0x0800u) != 0u) {
        goto inst_fault;
      }
      {
        int32_t off = sext((insn & 0x7FFu) << 1, 12);
        next_pc = (uint32_t)((int32_t)(pc + 4u) + off);
        cov_edge(vm, next_pc);
      }
      break;
    }

    default:
      goto inst_fault;
    }

    vm->r[15] = next_pc;
    continue;

  mem_fault:
    vm->fault_pc = pc;
    vm->fault_insn = insn;
    return THUMB_FAULT_MEM;

  inst_fault:
    vm->fault_pc = pc;
    vm->fault_insn = insn;
    return THUMB_FAULT_INST;
  }
}
