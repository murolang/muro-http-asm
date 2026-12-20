/* Verify the assembled Cortex-M0+ division helpers in
   board/w5500-evb-pico/aeabi_div.s by running the linked ELF inside
   fuzz/thumb_vm.c against native C division across boundary values
   and 10,000 pseudorandom inputs. */

#include "thumb_vm.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static struct thumb_img g_img;
static struct thumb_vm g_vm;
static uint32_t sym_udiv;
static uint32_t sym_idiv;

static void check_u(uint32_t num, uint32_t den) {
  int rc;
  thumb_vm_reset_call(&g_vm, sym_udiv, num, den, 0u, 0u, NULL, 0u);
  rc = thumb_vm_run(&g_vm);
  if (rc != THUMB_OK) {
    fprintf(stderr, "FAIL uidivmod(%u, %u): vm rc=%d\n", num, den, rc);
    exit(1);
  }
  if (den == 0u) {
    if (g_vm.r[0] != 0u) {
      fprintf(stderr, "FAIL uidivmod(%u, 0): got q=%u want 0\n", num, g_vm.r[0]);
      exit(1);
    }
    return;
  }
  if (g_vm.r[0] != num / den || g_vm.r[1] != num % den) {
    fprintf(stderr, "FAIL uidivmod(0x%08x, 0x%08x): got q=0x%08x r=0x%08x want q=0x%08x r=0x%08x\n",
            num, den, g_vm.r[0], g_vm.r[1], num / den, num % den);
    exit(1);
  }
}

static void check_i(int32_t num, int32_t den) {
  int rc;
  int32_t q_got, r_got;
  thumb_vm_reset_call(&g_vm, sym_idiv, (uint32_t)num, (uint32_t)den, 0u, 0u, NULL, 0u);
  rc = thumb_vm_run(&g_vm);
  if (rc != THUMB_OK) {
    fprintf(stderr, "FAIL idivmod(%d, %d): vm rc=%d\n", num, den, rc);
    exit(1);
  }
  q_got = (int32_t)g_vm.r[0];
  r_got = (int32_t)g_vm.r[1];
  if (den == 0) {
    if (q_got != 0) {
      fprintf(stderr, "FAIL idivmod(%d, 0): got q=%d want 0\n", num, q_got);
      exit(1);
    }
    return;
  }
  if (num == INT32_MIN && den == -1) {
    if ((uint32_t)q_got != 0x80000000u || r_got != 0) {
      fprintf(stderr, "FAIL idivmod(INT32_MIN, -1): got q=0x%08x r=%d\n", (uint32_t)q_got, r_got);
      exit(1);
    }
    return;
  }
  if (q_got != num / den || r_got != num % den) {
    fprintf(stderr, "FAIL idivmod(%d, %d): got q=%d r=%d want q=%d r=%d\n",
            num, den, q_got, r_got, num / den, num % den);
    exit(1);
  }
}

static uint64_t xorshift(uint64_t *s) {
  uint64_t x = *s;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  *s = x;
  return x;
}

int main(int argc, char **argv) {
  static const uint32_t u_edge[] = {
    0u, 1u, 2u, 3u, 7u, 10u, 16u, 255u, 65535u, 65536u,
    0x7FFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, 0xFFFFFFFEu, 0xFFFFFFFFu
  };
  static const int32_t i_edge[] = {
    0, 1, -1, 2, -2, 3, -3, 7, -7, 10, -10, 1000, -1000,
    INT32_MAX, INT32_MAX - 1, INT32_MIN, INT32_MIN + 1
  };
  const char *elf = argc > 1 ? argv[1] : "build/w5500-evb-pico/aeabi-div.elf";
  uint64_t rng = 0x123456789abcdef0ull;
  size_t i, j;

  if (thumb_img_load(&g_img, elf) != 0) {
    fprintf(stderr, "FAIL test-aeabi-div: cannot load %s\n", elf);
    return 1;
  }
  if (thumb_img_sym(&g_img, "__aeabi_uidivmod", &sym_udiv) != 0 ||
      thumb_img_sym(&g_img, "__aeabi_idivmod", &sym_idiv) != 0) {
    fprintf(stderr, "FAIL test-aeabi-div: missing aeabi div symbols\n");
    return 1;
  }
  thumb_vm_init(&g_vm, &g_img, NULL, 0u);

  for (i = 0; i < sizeof u_edge / sizeof u_edge[0]; i++) {
    for (j = 0; j < sizeof u_edge / sizeof u_edge[0]; j++) {
      check_u(u_edge[i], u_edge[j]);
    }
  }
  for (i = 0; i < sizeof i_edge / sizeof i_edge[0]; i++) {
    for (j = 0; j < sizeof i_edge / sizeof i_edge[0]; j++) {
      check_i(i_edge[i], i_edge[j]);
    }
  }
  for (i = 0; i < 10000u; i++) {
    uint64_t r = xorshift(&rng);
    uint32_t a = (uint32_t)r;
    uint32_t b = (uint32_t)(r >> 32);
    check_u(a, b);
    check_u(a, (b & 0xFFu) + 1u);
    check_i((int32_t)a, (int32_t)b);
    check_i((int32_t)a, (int32_t)((b & 0x7Fu) + 1u) * ((i & 1u) ? -1 : 1));
  }

  printf("PASS aeabi-div (peak stack %u / %u bytes)\n",
         THUMB_STACK_TOP - g_vm.min_sp, THUMB_STACK_SIZE);
  thumb_img_free(&g_img);
  return 0;
}
