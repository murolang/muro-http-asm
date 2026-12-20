/* Differential test and coverage-guided libFuzzer harness comparing the
   assembled Cortex-M0 Thumb core (build/core-harness.elf, executed in
   fuzz/thumb_vm.c) against the C image of the exact same muro-http books
   (build/c-ref, emitted with the same 4096/4096 limits.muro).

   Covers all five linked books:
     - core/step.s       (stepFact, hand, methodView, pathView, versionView,
                          headerCount, headerName, headerValue, nameEq,
                          framedEndAt)
     - core/render.s     (httpRender, httpHead, httpChunked, httpDelim,
                          httpChunk, httpCode, httpCL, httpDeclared,
                          httpMalformed, httpInternal, httpNotImplemented,
                          httpTooLarge, httpExpect, httpContinue, plus
                          exact-boundary bkpt overflow traps)
     - core/ws_utf8.s    (utf8Step, utf8Feed, utf8Check, byteClass)
     - core/ws_frame.s   (parseHead, opOf, isControl, fragFault, fragNext,
                          fragTextual, closeKind, closeReply, codeProtocol,
                          codeInvalid, codeTooBig)
     - core/ws_upgrade.s (isUpgrade, upgradeCheck, upgradeStatus)

   Build modes:
     - libFuzzer:   clang -O2 -fsanitize=fuzzer,address,undefined ...
     - Standalone:  clang -O2 -DDIFF_STANDALONE -fsanitize=address,undefined ... */

#include "c_shim.h"
#include "thumb_vm.h"

#include "render.h"
#include "step.h"
#include "ws_frame.h"
#include "ws_upgrade.h"
#include "ws_utf8.h"

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARENA_BASE   THUMB_RAM_BASE
#define ARENA_LIMIT  THUMB_STACK_LOW
#define ARENA_POISON 0xA5u
#define GUARD_LEN    16u
#define GUARD_BYTE   0x5Au

#if defined(__linux__) && !defined(DIFF_STANDALONE)
/* Feed Thumb VM branch-edge hits directly into libFuzzer alongside
   Clang's SanitizerCoverage over the C reference books. */
__attribute__((section("__libfuzzer_extra_counters")))
static uint8_t g_thumb_cov[65536];
#define THUMB_COV_PTR  g_thumb_cov
#define THUMB_COV_SIZE ((uint32_t)sizeof g_thumb_cov)
#else
#define THUMB_COV_PTR  NULL
#define THUMB_COV_SIZE 0u
#endif

struct syms {
  uint32_t stepFact;
  uint32_t hand;
  uint32_t methodView;
  uint32_t pathView;
  uint32_t versionView;
  uint32_t headerCount;
  uint32_t headerName;
  uint32_t headerValue;
  uint32_t nameEq;
  uint32_t framedEndAt;

  uint32_t httpRender;
  uint32_t httpHead;
  uint32_t httpChunked;
  uint32_t httpDelim;
  uint32_t httpChunk;
  uint32_t httpCode;
  uint32_t httpCL;
  uint32_t httpDeclared;
  uint32_t httpMalformed;
  uint32_t httpInternal;
  uint32_t httpNotImplemented;
  uint32_t httpTooLarge;
  uint32_t httpExpect;
  uint32_t httpContinue;

  uint32_t ws_utf8_byteClass;
  uint32_t ws_utf8_utf8Step;
  uint32_t ws_utf8_utf8Feed;
  uint32_t ws_utf8_utf8Check;

  uint32_t ws_frame_parseHead;
  uint32_t ws_frame_opOf;
  uint32_t ws_frame_isControl;
  uint32_t ws_frame_fragFault;
  uint32_t ws_frame_fragNext;
  uint32_t ws_frame_fragTextual;
  uint32_t ws_frame_closeKind;
  uint32_t ws_frame_closeReply;
  uint32_t ws_frame_codeProtocol;
  uint32_t ws_frame_codeInvalid;
  uint32_t ws_frame_codeTooBig;

  uint32_t ws_upgrade_isUpgrade;
  uint32_t ws_upgrade_upgradeCheck;
  uint32_t ws_upgrade_upgradeStatus;
};

static struct thumb_img g_img;
static struct thumb_vm g_vm;
static struct syms g_sym;
static int g_inited;
static uint32_t g_peak_stack;
static uint64_t g_total_calls;
static uint64_t g_total_steps;

static void die_msg(const char *what) {
  fprintf(stderr, "DIFF FAIL: %s\n", what);
  abort();
}

static uint32_t must_sym(const char *name) {
  uint32_t addr = 0;
  if (thumb_img_sym(&g_img, name, &addr) != 0) {
    fprintf(stderr, "DIFF INIT FAIL: missing symbol %s\n", name);
    abort();
  }
  return addr;
}

static void init_once(void) {
  const char *elf;
  if (g_inited) {
    return;
  }
  elf = getenv("CORE_ELF");
  if (!elf || !elf[0]) {
    elf = "build/core-harness.elf";
  }
  if (thumb_img_load(&g_img, elf) != 0) {
    fprintf(stderr, "DIFF INIT FAIL: cannot load %s\n", elf);
    abort();
  }
  thumb_vm_init(&g_vm, &g_img, THUMB_COV_PTR, THUMB_COV_SIZE);

  g_sym.stepFact = must_sym("stepFact");
  g_sym.hand = must_sym("hand");
  g_sym.methodView = must_sym("methodView");
  g_sym.pathView = must_sym("pathView");
  g_sym.versionView = must_sym("versionView");
  g_sym.headerCount = must_sym("headerCount");
  g_sym.headerName = must_sym("headerName");
  g_sym.headerValue = must_sym("headerValue");
  g_sym.nameEq = must_sym("nameEq");
  g_sym.framedEndAt = must_sym("framedEndAt");

  g_sym.httpRender = must_sym("httpRender");
  g_sym.httpHead = must_sym("httpHead");
  g_sym.httpChunked = must_sym("httpChunked");
  g_sym.httpDelim = must_sym("httpDelim");
  g_sym.httpChunk = must_sym("httpChunk");
  g_sym.httpCode = must_sym("httpCode");
  g_sym.httpCL = must_sym("httpCL");
  g_sym.httpDeclared = must_sym("httpDeclared");
  g_sym.httpMalformed = must_sym("httpMalformed");
  g_sym.httpInternal = must_sym("httpInternal");
  g_sym.httpNotImplemented = must_sym("httpNotImplemented");
  g_sym.httpTooLarge = must_sym("httpTooLarge");
  g_sym.httpExpect = must_sym("httpExpect");
  g_sym.httpContinue = must_sym("httpContinue");

  g_sym.ws_utf8_byteClass = must_sym("ws_utf8_byteClass");
  g_sym.ws_utf8_utf8Step = must_sym("ws_utf8_utf8Step");
  g_sym.ws_utf8_utf8Feed = must_sym("ws_utf8_utf8Feed");
  g_sym.ws_utf8_utf8Check = must_sym("ws_utf8_utf8Check");

  g_sym.ws_frame_parseHead = must_sym("ws_frame_parseHead");
  g_sym.ws_frame_opOf = must_sym("ws_frame_opOf");
  g_sym.ws_frame_isControl = must_sym("ws_frame_isControl");
  g_sym.ws_frame_fragFault = must_sym("ws_frame_fragFault");
  g_sym.ws_frame_fragNext = must_sym("ws_frame_fragNext");
  g_sym.ws_frame_fragTextual = must_sym("ws_frame_fragTextual");
  g_sym.ws_frame_closeKind = must_sym("ws_frame_closeKind");
  g_sym.ws_frame_closeReply = must_sym("ws_frame_closeReply");
  g_sym.ws_frame_codeProtocol = must_sym("ws_frame_codeProtocol");
  g_sym.ws_frame_codeInvalid = must_sym("ws_frame_codeInvalid");
  g_sym.ws_frame_codeTooBig = must_sym("ws_frame_codeTooBig");

  g_sym.ws_upgrade_isUpgrade = must_sym("ws_upgrade_isUpgrade");
  g_sym.ws_upgrade_upgradeCheck = must_sym("ws_upgrade_upgradeCheck");
  g_sym.ws_upgrade_upgradeStatus = must_sym("ws_upgrade_upgradeStatus");

  g_inited = 1;
}

#define MAX_ARENA_INPUTS 16u

struct input_rec {
  uint32_t addr;
  const uint8_t *orig;
  size_t len;
};

struct arena {
  uint32_t pos;
  struct input_rec inputs[MAX_ARENA_INPUTS];
  size_t n_inputs;
};

struct guarded_buf {
  uint32_t pre;
  uint32_t ptr;
  uint32_t post;
  uint32_t size;
};

static void arena_reset(struct arena *a) {
  memset(g_vm.ram, ARENA_POISON, THUMB_ARENA_SIZE);
  a->pos = ARENA_BASE;
  a->n_inputs = 0;
}

static uint32_t arena_alloc(struct arena *a, size_t n, uint32_t align) {
  uint32_t p = (a->pos + (align - 1u)) & ~(align - 1u);
  if (n > ARENA_LIMIT - p) {
    die_msg("VM RAM arena exhausted");
  }
  a->pos = p + (uint32_t)n;
  return p;
}

static struct guarded_buf arena_alloc_guarded(struct arena *a, size_t n) {
  struct guarded_buf g;
  uint8_t guard[GUARD_LEN];
  uint32_t base;
  memset(guard, GUARD_BYTE, sizeof guard);
  /* GUARD_LEN is 16, so base + GUARD_LEN stays 8-byte aligned. */
  base = arena_alloc(a, GUARD_LEN + n + GUARD_LEN, 8u);
  g.pre = base;
  g.ptr = base + GUARD_LEN;
  g.post = g.ptr + (uint32_t)n;
  g.size = (uint32_t)n;
  if (thumb_vm_write(&g_vm, g.pre, guard, GUARD_LEN) != 0 ||
      thumb_vm_write(&g_vm, g.post, guard, GUARD_LEN) != 0) {
    die_msg("VM guard write failed");
  }
  if (n > 0) {
    memset(g_vm.ram + (g.ptr - THUMB_RAM_BASE), ARENA_POISON, n);
  }
  return g;
}

static void check_guarded(const char *label, struct guarded_buf g) {
  const uint8_t *pre = thumb_vm_ptr(&g_vm, g.pre, GUARD_LEN);
  const uint8_t *post = thumb_vm_ptr(&g_vm, g.post, GUARD_LEN);
  size_t i;
  if (!pre || !post) {
    die_msg("guard pointer OOB");
  }
  for (i = 0; i < GUARD_LEN; i++) {
    if (pre[i] != GUARD_BYTE) {
      fprintf(stderr, "DIFF PRE-GUARD CORRUPTED in %s at -%zu: got 0x%02x\n",
              label, GUARD_LEN - i, pre[i]);
      abort();
    }
    if (post[i] != GUARD_BYTE) {
      fprintf(stderr, "DIFF POST-GUARD CORRUPTED in %s at +%zu (size=%u): got 0x%02x\n",
              label, i, g.size, post[i]);
      abort();
    }
  }
}

static uint32_t arena_put(struct arena *a, const uint8_t *p, size_t n) {
  /* Place even zero-length slices at a valid RAM address so pointers stay well-formed. */
  uint32_t dst = arena_alloc(a, n ? n : 1u, 8u);
  if (a->n_inputs >= MAX_ARENA_INPUTS) {
    die_msg("too many tracked arena inputs");
  }
  if (n > 0) {
    if (thumb_vm_write(&g_vm, dst, p, n) != 0) {
      die_msg("VM write failed");
    }
  } else {
    uint8_t zero = 0;
    if (thumb_vm_write(&g_vm, dst, &zero, 1u) != 0) {
      die_msg("VM write failed");
    }
  }
  a->inputs[a->n_inputs].addr = dst;
  a->inputs[a->n_inputs].orig = p;
  a->inputs[a->n_inputs].len = n;
  a->n_inputs++;
  return dst;
}

static void arena_check_inputs(const char *label, const struct arena *a) {
  size_t i;
  for (i = 0; i < a->n_inputs; i++) {
    const struct input_rec *rec = &a->inputs[i];
    if (rec->len == 0) {
      const uint8_t *got = thumb_vm_ptr(&g_vm, rec->addr, 1u);
      if (!got || got[0] != 0u) {
        fprintf(stderr, "DIFF INPUT MUTATED in %s (empty input #%zu): got 0x%02x\n",
                label, i, got ? got[0] : 0xffu);
        abort();
      }
    } else {
      const uint8_t *got = thumb_vm_ptr(&g_vm, rec->addr, rec->len);
      if (!got) {
        die_msg("input pointer OOB");
      }
      if (memcmp(got, rec->orig, rec->len) != 0) {
        size_t k;
        for (k = 0; k < rec->len; k++) {
          if (got[k] != rec->orig[k]) {
            fprintf(stderr,
                    "DIFF INPUT MUTATED in %s (input #%zu at %zu/%zu): got 0x%02x want 0x%02x\n",
                    label, i, k, rec->len, got[k], rec->orig[k]);
            break;
          }
        }
        abort();
      }
    }
  }
}

static int run_vm(const char *label, uint32_t entry,
                  uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3,
                  const uint32_t *stack_args, size_t n_words, int allow_trap) {
  int rc;
  uint32_t used;
  g_vm.min_sp = THUMB_STACK_TOP;
  thumb_vm_reset_call(&g_vm, entry, r0, r1, r2, r3, stack_args, n_words);
  rc = thumb_vm_run(&g_vm);
  g_total_calls++;
  g_total_steps += g_vm.steps;
  used = THUMB_STACK_TOP - g_vm.min_sp;
  if (used > g_peak_stack) {
    g_peak_stack = used;
  }
  if (rc == THUMB_OK || (allow_trap && rc == THUMB_TRAP)) {
    return rc;
  }
  fprintf(stderr,
          "DIFF VM FAULT in %s: rc=%d pc=0x%08x addr=0x%08x insn=0x%04x steps=%u min_sp=0x%08x\n",
          label, rc, g_vm.fault_pc, g_vm.fault_addr, g_vm.fault_insn, g_vm.steps, g_vm.min_sp);
  abort();
}

static inline uint32_t lo32(uint64_t v) { return (uint32_t)v; }
static inline uint32_t hi32(uint64_t v) { return (uint32_t)(v >> 32); }
static inline uint64_t mk64(uint32_t lo, uint32_t hi) {
  return (uint64_t)lo | ((uint64_t)hi << 32);
}

static void check_slice_eq(const char *label, uint32_t vm_ptr, uint32_t vm_len, muro__slice ref) {
  const uint8_t *got;
  if ((size_t)vm_len != ref.n) {
    fprintf(stderr, "DIFF SLICE LEN in %s: thumb=%u c=%zu\n", label, vm_len, ref.n);
    abort();
  }
  if (vm_len == 0) {
    return;
  }
  got = thumb_vm_ptr(&g_vm, vm_ptr, vm_len);
  if (!got) {
    fprintf(stderr, "DIFF SLICE PTR OOB in %s: ptr=0x%08x len=%u\n", label, vm_ptr, vm_len);
    abort();
  }
  if (memcmp(got, ref.p, vm_len) != 0) {
    size_t i;
    for (i = 0; i < vm_len; i++) {
      if (got[i] != ref.p[i]) {
        fprintf(stderr, "DIFF SLICE BYTE in %s at %zu/%u: thumb=0x%02x c=0x%02x\n",
                label, i, vm_len, got[i], ref.p[i]);
        break;
      }
    }
    abort();
  }
}

static void check_u64_eq(const char *label, uint64_t got, uint64_t ref) {
  if (got != ref) {
    fprintf(stderr, "DIFF U64 in %s: thumb=%" PRIu64 " (0x%" PRIx64 ") c=%" PRIu64 " (0x%" PRIx64 ")\n",
            label, got, got, ref, ref);
    abort();
  }
}

/* ================================================================
   1. core/step.s differential
   ================================================================ */

static void unpack_out_c(c_step_Out o, uint64_t f[15]) {
  f[0]  = o.muro__as.out.muro__f_0;
  f[1]  = o.muro__as.out.muro__f_1;
  f[2]  = o.muro__as.out.muro__f_2;
  f[3]  = o.muro__as.out.muro__f_3;
  f[4]  = o.muro__as.out.muro__f_4;
  f[5]  = o.muro__as.out.muro__f_5;
  f[6]  = o.muro__as.out.muro__f_6;
  f[7]  = o.muro__as.out.muro__f_7;
  f[8]  = o.muro__as.out.muro__f_8;
  f[9]  = o.muro__as.out.muro__f_9;
  f[10] = o.muro__as.out.muro__f_10;
  f[11] = o.muro__as.out.muro__f_11;
  f[12] = o.muro__as.out.muro__f_12;
  f[13] = o.muro__as.out.muro__f_13;
  f[14] = o.muro__as.out.muro__f_14;
}

static c_step_St pack_st_c(const uint64_t s[8]) {
  c_step_St st;
  memset(&st, 0, sizeof st);
  st.muro__field_tag = c_step_muro__tag_St_st;
  st.muro__as.st.muro__f_0 = s[0];
  st.muro__as.st.muro__f_1 = s[1];
  st.muro__as.st.muro__f_2 = s[2];
  st.muro__as.st.muro__f_3 = s[3];
  st.muro__as.st.muro__f_4 = s[4];
  st.muro__as.st.muro__f_5 = s[5];
  st.muro__as.st.muro__f_6 = s[6];
  st.muro__as.st.muro__f_7 = s[7];
  return st;
}

static void diff_step_fact(const uint64_t st[8], uint64_t fact,
                           const uint8_t *buf, size_t buf_n,
                           uint64_t max, uint64_t n, uint64_t owed,
                           uint64_t now, uint64_t dl, uint64_t idle,
                           uint64_t out_fields[15]) {
  struct arena a;
  struct guarded_buf out_buf;
  uint32_t buf_addr;
  uint32_t sargs[30];
  uint32_t raw_out[30];
  uint64_t c_fields[15];
  c_step_Out c_out;
  int i;

  arena_reset(&a);
  out_buf = arena_alloc_guarded(&a, 120u);
  buf_addr = arena_put(&a, buf, buf_n);

  /* Match glue/abi.s layout for stepFact:
     r0 = out_ptr, r1 = pad, r2/r3 = st[0],
     stack[0..13]  = st[1..7],
     stack[14..15] = fact,
     stack[16..17] = (buf_addr, buf_n),
     stack[18..29] = max, n, owed, now, dl, idle. */
  for (i = 0; i < 7; i++) {
    sargs[i * 2] = lo32(st[i + 1]);
    sargs[i * 2 + 1] = hi32(st[i + 1]);
  }
  sargs[14] = lo32(fact);
  sargs[15] = hi32(fact);
  sargs[16] = buf_addr;
  sargs[17] = (uint32_t)buf_n;
  sargs[18] = lo32(max);   sargs[19] = hi32(max);
  sargs[20] = lo32(n);     sargs[21] = hi32(n);
  sargs[22] = lo32(owed);  sargs[23] = hi32(owed);
  sargs[24] = lo32(now);   sargs[25] = hi32(now);
  sargs[26] = lo32(dl);    sargs[27] = hi32(dl);
  sargs[28] = lo32(idle);  sargs[29] = hi32(idle);

  run_vm("stepFact", g_sym.stepFact, out_buf.ptr, 0u, lo32(st[0]), hi32(st[0]), sargs, 30u, 0);
  check_guarded("stepFact", out_buf);
  arena_check_inputs("stepFact", &a);
  if (thumb_vm_read(&g_vm, out_buf.ptr, raw_out, sizeof raw_out) != 0) {
    die_msg("stepFact read out");
  }

  c_out = c_step_stepFact(pack_st_c(st), fact, muro__slice_of(buf, buf_n),
                          max, n, owed, now, dl, idle);
  unpack_out_c(c_out, c_fields);

  for (i = 0; i < 15; i++) {
    uint64_t got = mk64(raw_out[i * 2], raw_out[i * 2 + 1]);
    if (got != c_fields[i]) {
      fprintf(stderr,
              "DIFF stepFact field %d (fact=%" PRIu64 " buf_n=%zu): thumb=%" PRIu64 " c=%" PRIu64 "\n",
              i, fact, buf_n, got, c_fields[i]);
      abort();
    }
    if (out_fields) {
      out_fields[i] = got;
    }
  }
}

static void diff_hand(const uint64_t in[13], uint64_t out_fields[15]) {
  struct arena a;
  struct guarded_buf out_buf;
  uint32_t sargs[24];
  uint32_t raw_out[30];
  uint64_t c_fields[15];
  c_step_Out c_out;
  int i;

  arena_reset(&a);
  out_buf = arena_alloc_guarded(&a, 120u);
  for (i = 0; i < 12; i++) {
    sargs[i * 2] = lo32(in[i + 1]);
    sargs[i * 2 + 1] = hi32(in[i + 1]);
  }
  run_vm("hand", g_sym.hand, out_buf.ptr, 0u, lo32(in[0]), hi32(in[0]), sargs, 24u, 0);
  check_guarded("hand", out_buf);
  if (thumb_vm_read(&g_vm, out_buf.ptr, raw_out, sizeof raw_out) != 0) {
    die_msg("hand read out");
  }

  c_out = c_step_hand(in[0], in[1], in[2], in[3], in[4], in[5], in[6],
                      in[7], in[8], in[9], in[10], in[11], in[12]);
  unpack_out_c(c_out, c_fields);

  for (i = 0; i < 15; i++) {
    uint64_t got = mk64(raw_out[i * 2], raw_out[i * 2 + 1]);
    if (got != c_fields[i]) {
      fprintf(stderr, "DIFF hand field %d: thumb=%" PRIu64 " c=%" PRIu64 "\n", i, got, c_fields[i]);
      abort();
    }
    if (out_fields) {
      out_fields[i] = got;
    }
  }
}

static void diff_http_views(const uint8_t *buf, size_t n) {
  static const uint8_t probe[] = "host";
  struct arena a;
  uint32_t buf_addr, p_addr;
  muro__slice s = muro__slice_of(buf, n);
  uint64_t hc_thumb, hc_c, lim, idx;

  arena_reset(&a);
  buf_addr = arena_put(&a, buf, n);
  p_addr = arena_put(&a, probe, 4u);

  run_vm("methodView", g_sym.methodView, buf_addr, (uint32_t)n, 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("methodView", &a);
  check_slice_eq("methodView", g_vm.r[0], g_vm.r[1], c_step_methodView(s));

  run_vm("pathView", g_sym.pathView, buf_addr, (uint32_t)n, 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("pathView", &a);
  check_slice_eq("pathView", g_vm.r[0], g_vm.r[1], c_step_pathView(s));

  run_vm("versionView", g_sym.versionView, buf_addr, (uint32_t)n, 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("versionView", &a);
  check_slice_eq("versionView", g_vm.r[0], g_vm.r[1], c_step_versionView(s));

  run_vm("headerCount", g_sym.headerCount, buf_addr, (uint32_t)n, 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("headerCount", &a);
  hc_thumb = mk64(g_vm.r[0], g_vm.r[1]);
  hc_c = c_step_headerCount(s);
  check_u64_eq("headerCount", hc_thumb, hc_c);

  lim = hc_c < 8u ? hc_c + 1u : 8u;
  for (idx = 0; idx < lim; idx++) {
    muro__slice nm_c, vl_c;
    run_vm("headerName", g_sym.headerName, buf_addr, (uint32_t)n, lo32(idx), hi32(idx), NULL, 0u, 0);
    arena_check_inputs("headerName", &a);
    nm_c = c_step_headerName(s, idx);
    check_slice_eq("headerName", g_vm.r[0], g_vm.r[1], nm_c);

    if (nm_c.n > 0) {
      uint32_t nm_addr = g_vm.r[0];
      uint32_t nm_len = g_vm.r[1];
      c_step_Bool eq_c;
      run_vm("nameEq", g_sym.nameEq, nm_addr, nm_len, p_addr, 4u, NULL, 0u, 0);
      arena_check_inputs("nameEq", &a);
      eq_c = c_step_nameEq(nm_c, muro__slice_of(probe, 4u));
      check_u64_eq("nameEq", g_vm.r[0], (uint64_t)eq_c);
    }

    run_vm("headerValue", g_sym.headerValue, buf_addr, (uint32_t)n, lo32(idx), hi32(idx), NULL, 0u, 0);
    arena_check_inputs("headerValue", &a);
    vl_c = c_step_headerValue(s, idx);
    check_slice_eq("headerValue", g_vm.r[0], g_vm.r[1], vl_c);
  }
}

static uint64_t diff_framed_end(uint64_t hend, uint64_t te, uint64_t sawCL, uint64_t cl,
                                const uint8_t *buf, size_t n) {
  struct arena a;
  uint32_t buf_addr;
  uint32_t sargs[6];
  uint64_t got, ref;

  arena_reset(&a);
  buf_addr = arena_put(&a, buf, n);
  sargs[0] = lo32(sawCL); sargs[1] = hi32(sawCL);
  sargs[2] = lo32(cl);    sargs[3] = hi32(cl);
  sargs[4] = buf_addr;    sargs[5] = (uint32_t)n;
  run_vm("framedEndAt", g_sym.framedEndAt, lo32(hend), hi32(hend), lo32(te), hi32(te), sargs, 6u, 0);
  arena_check_inputs("framedEndAt", &a);
  got = mk64(g_vm.r[0], g_vm.r[1]);
  ref = c_step_framedEndAt(hend, te, sawCL, cl, muro__slice_of(buf, n));
  check_u64_eq("framedEndAt", got, ref);
  return got;
}

static void remember_st(uint64_t st[8], const uint64_t out[15]) {
  st[0] = out[0];  /* phase */
  st[1] = out[1];  /* code */
  st[2] = out[8];  /* left */
  st[3] = out[10]; /* keep */
  st[4] = out[11]; /* hend */
  st[5] = out[12]; /* te */
  st[6] = out[13]; /* sawCL */
  st[7] = out[14]; /* cl */
}

static void run_step_single_wire(const uint8_t *data, size_t size,
                                 uint64_t max_body, uint64_t now,
                                 uint64_t bytes_out_copy[15]) {
  uint64_t st[8];
  uint64_t out[15];
  uint64_t idle = 30000u;

  if (size > 4200u) {
    size = 4200u;
  }

  diff_http_views(data, size);

  memset(st, 0, sizeof st);
  diff_step_fact(st, 1u /* ACCEPTED */, NULL, 0u, max_body, 0u, 0u, now, 0u, idle, out);
  remember_st(st, out);

  diff_step_fact(st, 2u /* BYTES */, data, size, max_body, 0u, 0u, now + 5u, 0u, idle, out);
  if (bytes_out_copy) {
    memcpy(bytes_out_copy, out, sizeof out);
  }
  remember_st(st, out);

  /* If Expect: 100-continue interim (span 6), ack it with WROTE. */
  if (out[6] == 6u) {
    diff_step_fact(st, 4u /* WROTE */, data, size, max_body, 62u, 62u, now + 10u, 0u, idle, out);
    remember_st(st, out);
  }

  /* If handler decision owed (span 2, phase 3, code 0), exercise hand() and WROTE. */
  if (out[6] == 2u && out[0] == 3u && out[1] == 0u) {
    uint64_t hin[13];
    uint64_t hout[15];
    uint64_t end;
    memset(hin, 0, sizeof hin);
    hin[0] = st[3]; /* keep */
    hin[2] = (size & 1u); /* bad */
    hin[8] = 1u; /* fit */
    hin[9] = st[4];  /* hend */
    hin[10] = st[5]; /* te */
    hin[11] = st[6]; /* sawCL */
    hin[12] = st[7]; /* cl */
    diff_hand(hin, hout);
    remember_st(st, hout);
    end = diff_framed_end(st[4], st[5], st[6], st[7], data, size);
    if (st[3] == 0u && end > 0u && end <= size) {
      diff_step_fact(st, 4u /* WROTE */, data + end, size - (size_t)end,
                     max_body, 100u, 100u, now + 15u, 0u, idle, out);
      remember_st(st, out);
    } else {
      diff_step_fact(st, 4u /* WROTE */, data, size, max_body, 100u, 100u, now + 15u, 0u, idle, out);
      remember_st(st, out);
    }
  } else {
    (void)diff_framed_end(st[4], st[5], st[6], st[7], data, size);
    /* Exercise PEER_CLOSED and NOW on the resulting state. */
    diff_step_fact(st, 3u /* PEER */, data, size, max_body, 0u, 0u, now + 20u, out[9], idle, out);
    diff_step_fact(st, 6u /* NOW */, data, size, max_body, 0u, 0u, now + idle + 1u, out[9], idle, out);
  }
}

static void fuzz_step_single(const uint8_t *data, size_t size) {
  uint64_t max_body = 4096u;
  uint64_t now = 1000u;
  size_t off = 0;

  if (size >= 2) {
    static const uint64_t caps[] = {0u, 4u, 128u, 4096u, 16384u, 65536u};
    max_body = caps[data[0] % 6u];
    if (data[1] & 1u) {
      now = UINT64_MAX - 10u; /* exercise 64-bit clock wrap boundary */
    }
    off = 2;
  }
  run_step_single_wire(data + off, size - off, max_body, now, NULL);
}

static void fuzz_step_script(const uint8_t *data, size_t size) {
  uint8_t buf[8192];
  size_t filled = 0;
  uint64_t st[8];
  uint64_t out[15];
  uint64_t wake = 0;
  uint64_t now = 1000u;
  uint64_t max_body = 4096u;
  uint64_t idle = 30000u;
  size_t pos = 0;
  int steps = 0;

  memset(st, 0, sizeof st);
  diff_step_fact(st, 1u, NULL, 0u, max_body, 0u, 0u, now, 0u, idle, out);
  remember_st(st, out);
  wake = out[9];

  while (pos < size && steps < 24) {
    uint8_t op = data[pos++];
    steps++;
    switch (op & 7u) {
    case 0: /* Append bytes + FACT_BYTES */
    case 1: {
      size_t n;
      uint32_t fact = (op & 7u) == 0 ? 2u : 3u;
      if (pos >= size) return;
      n = data[pos++];
      if (n > size - pos) n = size - pos;
      if (n > sizeof buf - filled) n = sizeof buf - filled;
      if (n > 0) {
        memcpy(buf + filled, data + pos, n);
        filled += n;
        pos += n;
      }
      diff_step_fact(st, fact, buf, filled, max_body, 0u, 0u, now, 0u, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    case 2: { /* hand() */
      uint64_t hin[13];
      uint8_t fl = pos < size ? data[pos++] : 0u;
      memset(hin, 0, sizeof hin);
      hin[0] = st[3];
      hin[1] = (fl & 1u);
      hin[2] = (fl >> 1) & 1u;
      hin[3] = (fl >> 2) & 1u;
      hin[4] = (fl >> 3) & 1u;
      hin[5] = (fl >> 4) & 1u;
      hin[6] = (fl >> 5) & 1u;
      hin[7] = (fl >> 6) & 1u;
      hin[8] = (fl >> 7) & 1u;
      hin[9] = st[4];
      hin[10] = st[5];
      hin[11] = st[6];
      hin[12] = st[7];
      diff_hand(hin, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    case 3: { /* WROTE */
      uint64_t n = pos < size ? data[pos++] : 64u;
      uint64_t owed = pos < size ? data[pos++] : n;
      uint64_t end = diff_framed_end(st[4], st[5], st[6], st[7], buf, filled);
      if (st[3] == 0u && end > 0u && end <= filled && n >= owed) {
        memmove(buf, buf + end, filled - (size_t)end);
        filled -= (size_t)end;
      }
      diff_step_fact(st, 4u, buf, filled, max_body, n, owed, now, 0u, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    case 4: { /* WRITE_FAILED */
      diff_step_fact(st, 5u, buf, filled, max_body, 0u, 0u, now, 0u, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    case 5: { /* NOW */
      uint8_t mode = pos < size ? data[pos++] : 0u;
      uint64_t dl = (mode & 1u) ? wake : 0u;
      now += (mode & 2u) ? (idle + 1u) : 100u;
      diff_step_fact(st, 6u, buf, filled, max_body, 0u, 0u, now, dl, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    case 6: { /* Pad with 'A' to probe the 4096-byte header limit boundary */
      size_t want = pos < size ? ((size_t)data[pos++] * 17u) : 4097u;
      if (want > 4200u - (filled < 4200u ? filled : 4200u)) {
        want = filled < 4200u ? (4200u - filled) : 0u;
      }
      memset(buf + filled, 'A', want);
      filled += want;
      diff_step_fact(st, 2u, buf, filled, max_body, 0u, 0u, now, 0u, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    default: { /* Append CRLFCRLF */
      static const uint8_t crlf2[4] = "\r\n\r\n";
      if (filled + 4u <= sizeof buf) {
        memcpy(buf + filled, crlf2, 4u);
        filled += 4u;
      }
      diff_step_fact(st, 2u, buf, filled, max_body, 0u, 0u, now, 0u, idle, out);
      remember_st(st, out);
      wake = out[9];
      break;
    }
    }
  }
}

/* ================================================================
   2. core/render.s differential + overflow trap checks
   ================================================================ */

static void diff_render_date_fn(const char *label, uint32_t sym,
                                muro__slice (*c_fn)(muro__slice),
                                const uint8_t *date, size_t date_n, int test_trap) {
  struct arena a;
  struct guarded_buf out_buf;
  uint32_t date_addr;
  muro__slice ref;
  uint32_t cap = 4096u;

  arena_reset(&a);
  out_buf = arena_alloc_guarded(&a, cap);
  date_addr = arena_put(&a, date, date_n);

  run_vm(label, sym, out_buf.ptr, cap, date_addr, (uint32_t)date_n, NULL, 0u, 0);
  check_guarded(label, out_buf);
  arena_check_inputs(label, &a);
  ref = c_fn(muro__slice_of(date, date_n));
  check_slice_eq(label, g_vm.r[0], g_vm.r[1], ref);

  if (test_trap && ref.n > 0 && ref.n <= cap) {
    struct guarded_buf exact_buf, short_buf;
    int rc;
    /* Exact fit must succeed without touching the adjacent post-guard. */
    exact_buf = arena_alloc_guarded(&a, ref.n);
    run_vm(label, sym, exact_buf.ptr, (uint32_t)ref.n, date_addr, (uint32_t)date_n, NULL, 0u, 0);
    check_guarded(label, exact_buf);
    arena_check_inputs(label, &a);
    check_slice_eq(label, g_vm.r[0], g_vm.r[1], ref);
    /* One byte short must trap via muro_trap (bkpt #0) and never write past cap. */
    short_buf = arena_alloc_guarded(&a, ref.n - 1u);
    rc = run_vm(label, sym, short_buf.ptr, (uint32_t)(ref.n - 1u), date_addr, (uint32_t)date_n, NULL, 0u, 1);
    check_guarded(label, short_buf);
    arena_check_inputs(label, &a);
    if (rc != THUMB_TRAP) {
      fprintf(stderr, "DIFF TRAP FAIL in %s: cap=%zu expected THUMB_TRAP got %d\n",
              label, ref.n - 1u, rc);
      abort();
    }
  }
}

static void fuzz_render(const uint8_t *data, size_t size) {
  struct arena a;
  uint64_t status = 200u;
  uint64_t keep = 0u;
  uint64_t omit = 0u;
  uint64_t decl = 0u;
  const uint8_t *reason = (const uint8_t *)"OK";
  size_t reason_n = 2u;
  const uint8_t *date = (const uint8_t *)"Thu, 01 Jan 1970 00:00:00 GMT";
  size_t date_n = 29u;
  const uint8_t *extra = (const uint8_t *)"";
  size_t extra_n = 0u;
  const uint8_t *body = (const uint8_t *)"";
  size_t body_n = 0u;
  size_t pos = 0;

  if (size >= 4) {
    static const uint64_t codes[] = {
      0u, 100u, 200u, 201u, 204u, 400u, 401u, 404u, 405u, 413u, 414u, 417u,
      426u, 431u, 500u, 501u, 503u, 999999999999ull, UINT64_MAX
    };
    uint8_t sel = data[pos++];
    uint8_t fl = data[pos++];
    keep = fl & 1u;
    omit = (fl >> 1) & 1u;
    if ((fl & 4u) && size - pos >= 8) {
      memcpy(&status, data + pos, 8u);
      pos += 8;
    } else {
      status = codes[sel % (sizeof codes / sizeof codes[0])];
    }
    if ((fl & 8u) && size - pos >= 8) {
      memcpy(&decl, data + pos, 8u);
      pos += 8;
    } else {
      decl = status;
    }
    if (pos < size) {
      size_t rem = size - pos;
      size_t r_n = rem > 0 ? (data[pos] % 32u) : 0u;
      size_t d_n = rem > 1 ? (data[pos + 1] % 48u) : 0u;
      size_t e_n = rem > 2 ? (data[pos + 2] % 64u) : 0u;
      if (rem >= 3) {
        pos += 3;
        rem -= 3;
        if (r_n > rem) r_n = rem;
        reason = data + pos; reason_n = r_n; pos += r_n; rem -= r_n;
        if (d_n > rem) d_n = rem;
        date = data + pos; date_n = d_n; pos += d_n; rem -= d_n;
        if (e_n > rem) e_n = rem;
        extra = data + pos; extra_n = e_n; pos += e_n; rem -= e_n;
        if (rem > 1024u) rem = 1024u;
        body = data + pos; body_n = rem;
      }
    }
  }

  /* 1. Single-arg date protocol builders + exact-fit overflow traps. */
  diff_render_date_fn("httpMalformed", g_sym.httpMalformed, c_render_httpMalformed, date, date_n, 1);
  diff_render_date_fn("httpInternal", g_sym.httpInternal, c_render_httpInternal, date, date_n, 0);
  diff_render_date_fn("httpNotImplemented", g_sym.httpNotImplemented, c_render_httpNotImplemented, date, date_n, 0);
  diff_render_date_fn("httpTooLarge", g_sym.httpTooLarge, c_render_httpTooLarge, date, date_n, 0);
  diff_render_date_fn("httpExpect", g_sym.httpExpect, c_render_httpExpect, date, date_n, 0);
  diff_render_date_fn("httpContinue", g_sym.httpContinue, c_render_httpContinue, date, date_n, 1);

  /* 2. httpCode, httpCL, httpDeclared, httpChunk (fresh guarded output each). */
  {
    struct guarded_buf out_buf;
    uint32_t body_addr;
    uint32_t cap = 4096u;

    arena_reset(&a);
    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpCode", g_sym.httpCode, out_buf.ptr, cap, lo32(status), hi32(status), NULL, 0u, 0);
    check_guarded("httpCode", out_buf);
    check_slice_eq("httpCode", g_vm.r[0], g_vm.r[1], c_render_httpCode(status));

    arena_reset(&a);
    out_buf = arena_alloc_guarded(&a, cap);
    body_addr = arena_put(&a, body, body_n);
    run_vm("httpCL", g_sym.httpCL, out_buf.ptr, cap, body_addr, (uint32_t)body_n, NULL, 0u, 0);
    check_guarded("httpCL", out_buf);
    arena_check_inputs("httpCL", &a);
    check_slice_eq("httpCL", g_vm.r[0], g_vm.r[1], c_render_httpCL(muro__slice_of(body, body_n)));

    arena_reset(&a);
    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpDeclared", g_sym.httpDeclared, out_buf.ptr, cap, lo32(decl), hi32(decl), NULL, 0u, 0);
    check_guarded("httpDeclared", out_buf);
    check_slice_eq("httpDeclared", g_vm.r[0], g_vm.r[1], c_render_httpDeclared(decl));

    arena_reset(&a);
    out_buf = arena_alloc_guarded(&a, cap);
    body_addr = arena_put(&a, body, body_n);
    run_vm("httpChunk", g_sym.httpChunk, out_buf.ptr, cap, body_addr, (uint32_t)body_n, NULL, 0u, 0);
    check_guarded("httpChunk", out_buf);
    arena_check_inputs("httpChunk", &a);
    check_slice_eq("httpChunk", g_vm.r[0], g_vm.r[1], c_render_httpChunk(muro__slice_of(body, body_n)));
  }

  /* 3. httpRender, httpHead, httpChunked, httpDelim (fresh guarded output each). */
  {
    struct guarded_buf out_buf;
    uint32_t r_addr, d_addr, e_addr, b_addr;
    uint32_t cap = 8192u;
    uint32_t sargs[12];
    muro__slice r_s = muro__slice_of(reason, reason_n);
    muro__slice d_s = muro__slice_of(date, date_n);
    muro__slice e_s = muro__slice_of(extra, extra_n);
    muro__slice b_s = muro__slice_of(body, body_n);
    muro__slice ref;

    arena_reset(&a);
    r_addr = arena_put(&a, reason, reason_n);
    d_addr = arena_put(&a, date, date_n);
    e_addr = arena_put(&a, extra, extra_n);
    b_addr = arena_put(&a, body, body_n);

    sargs[0] = r_addr; sargs[1] = (uint32_t)reason_n;
    sargs[2] = d_addr; sargs[3] = (uint32_t)date_n;
    sargs[4] = e_addr; sargs[5] = (uint32_t)extra_n;
    sargs[6] = b_addr; sargs[7] = (uint32_t)body_n;
    sargs[8] = lo32(keep); sargs[9] = hi32(keep);
    sargs[10] = lo32(omit); sargs[11] = hi32(omit);
    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpRender", g_sym.httpRender, out_buf.ptr, cap, lo32(status), hi32(status), sargs, 12u, 0);
    check_guarded("httpRender", out_buf);
    arena_check_inputs("httpRender", &a);
    ref = c_render_httpRender(status, r_s, d_s, e_s, b_s, keep, omit);
    check_slice_eq("httpRender", g_vm.r[0], g_vm.r[1], ref);

    sargs[6] = lo32(decl); sargs[7] = hi32(decl);
    sargs[8] = lo32(keep); sargs[9] = hi32(keep);
    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpHead", g_sym.httpHead, out_buf.ptr, cap, lo32(status), hi32(status), sargs, 10u, 0);
    check_guarded("httpHead", out_buf);
    arena_check_inputs("httpHead", &a);
    check_slice_eq("httpHead", g_vm.r[0], g_vm.r[1],
                   c_render_httpHead(status, r_s, d_s, e_s, decl, keep));

    sargs[6] = lo32(keep); sargs[7] = hi32(keep);
    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpChunked", g_sym.httpChunked, out_buf.ptr, cap, lo32(status), hi32(status), sargs, 8u, 0);
    check_guarded("httpChunked", out_buf);
    arena_check_inputs("httpChunked", &a);
    check_slice_eq("httpChunked", g_vm.r[0], g_vm.r[1],
                   c_render_httpChunked(status, r_s, d_s, e_s, keep));

    out_buf = arena_alloc_guarded(&a, cap);
    run_vm("httpDelim", g_sym.httpDelim, out_buf.ptr, cap, lo32(status), hi32(status), sargs, 6u, 0);
    check_guarded("httpDelim", out_buf);
    arena_check_inputs("httpDelim", &a);
    check_slice_eq("httpDelim", g_vm.r[0], g_vm.r[1],
                   c_render_httpDelim(status, r_s, d_s, e_s));
  }
}

/* ================================================================
   3. core/ws_utf8.s differential
   ================================================================ */

static void fuzz_ws_utf8(const uint8_t *data, size_t size) {
  struct arena a;
  uint32_t buf_addr;
  uint32_t init_st = 0u;
  uint32_t st_t;
  c_ws_utf8_Utf8 st_c;
  size_t i;

  if (size > 0) {
    init_st = data[0] % 9u;
    data++;
    size--;
  }
  if (size > 2048u) {
    size = 2048u;
  }

  st_t = init_st;
  st_c = (c_ws_utf8_Utf8)init_st;
  for (i = 0; i < size; i++) {
    run_vm("utf8Step", g_sym.ws_utf8_utf8Step, st_t, data[i], 0u, 0u, NULL, 0u, 0);
    st_t = g_vm.r[0];
    st_c = c_ws_utf8_utf8Step(st_c, data[i]);
    check_u64_eq("utf8Step", st_t, (uint64_t)st_c);
  }

  arena_reset(&a);
  buf_addr = arena_put(&a, data, size);
  run_vm("utf8Feed", g_sym.ws_utf8_utf8Feed, init_st, buf_addr, (uint32_t)size, 0u, NULL, 0u, 0);
  arena_check_inputs("utf8Feed", &a);
  check_u64_eq("utf8Feed", g_vm.r[0],
               (uint64_t)c_ws_utf8_utf8Feed((c_ws_utf8_Utf8)init_st, muro__slice_of(data, size)));

  run_vm("utf8Check", g_sym.ws_utf8_utf8Check, buf_addr, (uint32_t)size, 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("utf8Check", &a);
  check_u64_eq("utf8Check", g_vm.r[0],
               (uint64_t)c_ws_utf8_utf8Check(muro__slice_of(data, size)));
}

/* ================================================================
   4. core/ws_frame.s differential
   ================================================================ */

static void diff_parse_head(const uint8_t *buf, size_t n, uint32_t role, uint64_t max_len) {
  struct arena a;
  struct guarded_buf out_buf;
  uint32_t buf_addr;
  uint32_t sargs[2];
  uint32_t raw[14];
  c_ws_frame_Head ch;
  uint64_t cf[7];
  int i;

  arena_reset(&a);
  out_buf = arena_alloc_guarded(&a, 56u);
  buf_addr = arena_put(&a, buf, n);
  sargs[0] = lo32(max_len);
  sargs[1] = hi32(max_len);

  run_vm("parseHead", g_sym.ws_frame_parseHead, out_buf.ptr, buf_addr, (uint32_t)n, role, sargs, 2u, 0);
  check_guarded("parseHead", out_buf);
  arena_check_inputs("parseHead", &a);
  if (thumb_vm_read(&g_vm, out_buf.ptr, raw, sizeof raw) != 0) {
    die_msg("parseHead read out");
  }

  ch = c_ws_frame_parseHead(muro__slice_of(buf, n), (c_ws_frame_Role)role, max_len);
  cf[0] = ch.muro__as.frame.muro__f_0;
  cf[1] = ch.muro__as.frame.muro__f_1;
  cf[2] = ch.muro__as.frame.muro__f_2;
  cf[3] = ch.muro__as.frame.muro__f_3;
  cf[4] = ch.muro__as.frame.muro__f_4;
  cf[5] = ch.muro__as.frame.muro__f_5;
  cf[6] = ch.muro__as.frame.muro__f_6;

  for (i = 0; i < 7; i++) {
    uint64_t got = mk64(raw[i * 2], raw[i * 2 + 1]);
    if (got != cf[i]) {
      fprintf(stderr, "DIFF parseHead field %d (role=%u max=%" PRIu64 " n=%zu): thumb=%" PRIu64 " c=%" PRIu64 "\n",
              i, role, max_len, n, got, cf[i]);
      abort();
    }
  }
}

static void fuzz_ws_frame(const uint8_t *data, size_t size) {
  static const uint64_t maxes[] = {0u, 1u, 125u, 126u, 2048u, 65535u, 65536u, UINT64_MAX};
  uint32_t role = 0u;
  uint64_t max_len = 2048u;
  uint64_t wire_op = 0u;
  uint64_t close_len = 0u;
  uint64_t close_code = 1000u;
  uint32_t reason_ok = 1u;
  size_t pos = 0;

  if (size >= 2) {
    uint8_t cfg = data[pos++];
    role = cfg & 1u;
    max_len = maxes[(cfg >> 1) & 7u];
    reason_ok = (cfg >> 4) & 1u;
    wire_op = data[pos++];
  }
  if (size - pos >= 4) {
    close_len = data[pos++];
    close_code = (uint64_t)data[pos] | ((uint64_t)data[pos + 1] << 8);
    pos += 2;
  }

  diff_parse_head(data + pos, size - pos < 32u ? size - pos : 32u, role, max_len);
  diff_parse_head(data + pos, size - pos < 32u ? size - pos : 32u, role ^ 1u, max_len);

  {
    uint32_t op_t;
    c_ws_frame_Op op_c;
    uint32_t frag = (uint32_t)(wire_op % 3u);
    uint32_t fin = (uint32_t)((wire_op >> 2) & 1u);

    run_vm("opOf", g_sym.ws_frame_opOf, lo32(wire_op), hi32(wire_op), 0u, 0u, NULL, 0u, 0);
    op_t = g_vm.r[0];
    op_c = c_ws_frame_opOf(wire_op);
    check_u64_eq("opOf", op_t, (uint64_t)op_c);

    run_vm("isControl", g_sym.ws_frame_isControl, op_t, 0u, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("isControl", g_vm.r[0], c_ws_frame_isControl(op_c));

    run_vm("fragFault", g_sym.ws_frame_fragFault, frag, op_t, fin, 0u, NULL, 0u, 0);
    check_u64_eq("fragFault", g_vm.r[0],
                 (uint64_t)c_ws_frame_fragFault((c_ws_frame_Frag)frag, op_c, (uint8_t)fin));

    run_vm("fragNext", g_sym.ws_frame_fragNext, frag, op_t, fin, 0u, NULL, 0u, 0);
    check_u64_eq("fragNext", g_vm.r[0],
                 (uint64_t)c_ws_frame_fragNext((c_ws_frame_Frag)frag, op_c, (uint8_t)fin));

    run_vm("fragTextual", g_sym.ws_frame_fragTextual, frag, op_t, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("fragTextual", g_vm.r[0],
                 c_ws_frame_fragTextual((c_ws_frame_Frag)frag, op_c));
  }

  {
    uint32_t sarg = reason_ok;
    uint32_t ck_t;
    c_ws_frame_Close ck_c;
    run_vm("closeKind", g_sym.ws_frame_closeKind,
           lo32(close_len), hi32(close_len), lo32(close_code), hi32(close_code), &sarg, 1u, 0);
    ck_t = g_vm.r[0];
    ck_c = c_ws_frame_closeKind(close_len, close_code, (uint8_t)reason_ok);
    check_u64_eq("closeKind", ck_t, (uint64_t)ck_c);

    run_vm("closeReply", g_sym.ws_frame_closeReply,
           ck_t, 0u, lo32(close_code), hi32(close_code), NULL, 0u, 0);
    check_u64_eq("closeReply", mk64(g_vm.r[0], g_vm.r[1]),
                 c_ws_frame_closeReply(ck_c, close_code));
  }
}

/* ================================================================
   5. core/ws_upgrade.s differential
   ================================================================ */

static void fuzz_ws_upgrade(const uint8_t *data, size_t size) {
  struct arena a;
  const uint8_t *parts[7];
  size_t lens[7];
  uint32_t addrs[7];
  uint64_t nver = 1u;
  uint64_t nkey = 1u;
  size_t pos = 0;
  int i;

  if (size >= 2) {
    nver = data[0] % 4u;
    nkey = data[1] % 4u;
    pos = 2;
  }
  for (i = 0; i < 7; i++) {
    if (pos < size) {
      size_t ln = data[pos++];
      if (ln > size - pos) ln = size - pos;
      if (ln > 128u) ln = 128u;
      parts[i] = data + pos;
      lens[i] = ln;
      pos += ln;
    } else {
      parts[i] = (const uint8_t *)"";
      lens[i] = 0u;
    }
  }

  arena_reset(&a);
  for (i = 0; i < 7; i++) {
    addrs[i] = arena_put(&a, parts[i], lens[i]);
  }

  run_vm("isUpgrade", g_sym.ws_upgrade_isUpgrade, addrs[2], (uint32_t)lens[2], 0u, 0u, NULL, 0u, 0);
  arena_check_inputs("isUpgrade", &a);
  check_u64_eq("isUpgrade", g_vm.r[0],
               c_ws_upgrade_isUpgrade(muro__slice_of(parts[2], lens[2])));

  {
    uint32_t sargs[14];
    uint32_t tag_t;
    c_ws_upgrade_Upgrade tag_c;
    sargs[0]  = addrs[2]; sargs[1]  = (uint32_t)lens[2]; /* upgrade */
    sargs[2]  = addrs[3]; sargs[3]  = (uint32_t)lens[3]; /* connection */
    sargs[4]  = addrs[4]; sargs[5]  = (uint32_t)lens[4]; /* host */
    sargs[6]  = addrs[5]; sargs[7]  = (uint32_t)lens[5]; /* wsver */
    sargs[8]  = lo32(nver); sargs[9]  = hi32(nver);      /* nver */
    sargs[10] = addrs[6]; sargs[11] = (uint32_t)lens[6]; /* key */
    sargs[12] = lo32(nkey); sargs[13] = hi32(nkey);      /* nkey */

    run_vm("upgradeCheck", g_sym.ws_upgrade_upgradeCheck,
           addrs[0], (uint32_t)lens[0], addrs[1], (uint32_t)lens[1], sargs, 14u, 0);
    arena_check_inputs("upgradeCheck", &a);
    tag_t = g_vm.r[0];
    tag_c = c_ws_upgrade_upgradeCheck(
        muro__slice_of(parts[0], lens[0]), muro__slice_of(parts[1], lens[1]),
        muro__slice_of(parts[2], lens[2]), muro__slice_of(parts[3], lens[3]),
        muro__slice_of(parts[4], lens[4]), muro__slice_of(parts[5], lens[5]),
        nver, muro__slice_of(parts[6], lens[6]), nkey);
    check_u64_eq("upgradeCheck", tag_t, (uint64_t)tag_c);

    run_vm("upgradeStatus", g_sym.ws_upgrade_upgradeStatus, tag_t, 0u, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("upgradeStatus", mk64(g_vm.r[0], g_vm.r[1]),
                 c_ws_upgrade_upgradeStatus(tag_c));
  }
}

/* ================================================================
   Unified entry point (libFuzzer & standalone)
   ================================================================ */

static void run_one_input(const uint8_t *data, size_t size) {
  init_once();
  muro_ref_reset();
  if (size == 0) {
    run_step_single_wire(data, 0u, 4096u, 1000u, NULL);
    return;
  }
  switch (data[0] % 7u) {
  case 0: fuzz_step_single(data + 1, size - 1); break;
  case 1: fuzz_step_script(data + 1, size - 1); break;
  case 2: fuzz_render(data + 1, size - 1); break;
  case 3: fuzz_ws_utf8(data + 1, size - 1); break;
  case 4: fuzz_ws_frame(data + 1, size - 1); break;
  case 5: fuzz_ws_upgrade(data + 1, size - 1); break;
  default:
    /* Mode 6: raw HTTP bytes directly against step.s without a sub-header. */
    run_step_single_wire(data + 1, size - 1, 4096u, 1000u, NULL);
    break;
  }
}

#ifndef DIFF_STANDALONE

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  run_one_input(data, size);
  return 0;
}

#else

static void check_expect_u64(const char *label, uint64_t got, uint64_t want) {
  if (got != want) {
    fprintf(stderr, "DIFF EXPECT in %s: got=%" PRIu64 " want=%" PRIu64 "\n", label, got, want);
    abort();
  }
}

/* Exhaustive small-domain equivalence checks across all five books. */
static void run_exhaustive(void) {
  uint32_t st, b, op, frag, fin, kind, rok;
  uint64_t w, code, len;

  /* 1. ws_utf8: all 256 byte classes and all 9x256 state transitions. */
  for (b = 0; b < 256u; b++) {
    run_vm("byteClass", g_sym.ws_utf8_byteClass, b, 0u, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("byteClass", g_vm.r[0], (uint64_t)c_ws_utf8_byteClass((uint8_t)b));
    for (st = 0; st < 9u; st++) {
      run_vm("utf8Step", g_sym.ws_utf8_utf8Step, st, b, 0u, 0u, NULL, 0u, 0);
      check_u64_eq("utf8Step", g_vm.r[0],
                   (uint64_t)c_ws_utf8_utf8Step((c_ws_utf8_Utf8)st, (uint8_t)b));
    }
  }

  /* 2. ws_frame constants & finite-state tables. */
  run_vm("codeProtocol", g_sym.ws_frame_codeProtocol, 0u, 0u, 0u, 0u, NULL, 0u, 0);
  check_u64_eq("codeProtocol", mk64(g_vm.r[0], g_vm.r[1]), c_ws_frame_codeProtocol());
  run_vm("codeInvalid", g_sym.ws_frame_codeInvalid, 0u, 0u, 0u, 0u, NULL, 0u, 0);
  check_u64_eq("codeInvalid", mk64(g_vm.r[0], g_vm.r[1]), c_ws_frame_codeInvalid());
  run_vm("codeTooBig", g_sym.ws_frame_codeTooBig, 0u, 0u, 0u, 0u, NULL, 0u, 0);
  check_u64_eq("codeTooBig", mk64(g_vm.r[0], g_vm.r[1]), c_ws_frame_codeTooBig());

  for (w = 0; w <= 20u; w++) {
    run_vm("opOf", g_sym.ws_frame_opOf, lo32(w), hi32(w), 0u, 0u, NULL, 0u, 0);
    check_u64_eq("opOf", g_vm.r[0], (uint64_t)c_ws_frame_opOf(w));
  }
  for (op = 0; op < 7u; op++) {
    run_vm("isControl", g_sym.ws_frame_isControl, op, 0u, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("isControl", g_vm.r[0], c_ws_frame_isControl((c_ws_frame_Op)op));
    for (frag = 0; frag < 3u; frag++) {
      run_vm("fragTextual", g_sym.ws_frame_fragTextual, frag, op, 0u, 0u, NULL, 0u, 0);
      check_u64_eq("fragTextual", g_vm.r[0],
                   c_ws_frame_fragTextual((c_ws_frame_Frag)frag, (c_ws_frame_Op)op));
      for (fin = 0; fin < 2u; fin++) {
        run_vm("fragFault", g_sym.ws_frame_fragFault, frag, op, fin, 0u, NULL, 0u, 0);
        check_u64_eq("fragFault", g_vm.r[0],
                     (uint64_t)c_ws_frame_fragFault((c_ws_frame_Frag)frag, (c_ws_frame_Op)op, (uint8_t)fin));
        run_vm("fragNext", g_sym.ws_frame_fragNext, frag, op, fin, 0u, NULL, 0u, 0);
        check_u64_eq("fragNext", g_vm.r[0],
                     (uint64_t)c_ws_frame_fragNext((c_ws_frame_Frag)frag, (c_ws_frame_Op)op, (uint8_t)fin));
      }
    }
  }

  /* 3. ws_frame closeKind/closeReply across all RFC 6455 close code ranges. */
  {
    static const uint64_t close_codes[] = {
      0u, 999u, 1000u, 1001u, 1002u, 1003u, 1004u, 1005u, 1006u, 1007u, 1008u,
      1009u, 1010u, 1011u, 1012u, 1015u, 1016u, 1100u, 2000u, 2999u, 3000u,
      3999u, 4000u, 4999u, 5000u, 65535u, UINT64_MAX
    };
    size_t ci;
    for (len = 0; len <= 4u; len++) {
      for (ci = 0; ci < sizeof close_codes / sizeof close_codes[0]; ci++) {
        code = close_codes[ci];
        for (rok = 0; rok < 2u; rok++) {
          uint32_t sarg = rok;
          run_vm("closeKind", g_sym.ws_frame_closeKind,
                 lo32(len), hi32(len), lo32(code), hi32(code), &sarg, 1u, 0);
          check_u64_eq("closeKind", g_vm.r[0],
                       (uint64_t)c_ws_frame_closeKind(len, code, (uint8_t)rok));
        }
      }
    }
    for (kind = 0; kind < 5u; kind++) {
      for (ci = 0; ci < sizeof close_codes / sizeof close_codes[0]; ci++) {
        code = close_codes[ci];
        run_vm("closeReply", g_sym.ws_frame_closeReply,
               kind, 0u, lo32(code), hi32(code), NULL, 0u, 0);
        check_u64_eq("closeReply", mk64(g_vm.r[0], g_vm.r[1]),
                     c_ws_frame_closeReply((c_ws_frame_Close)kind, code));
      }
    }
  }

  /* 4. ws_upgrade: all 8 upgrade status tags + canonical good/bad handshakes. */
  for (kind = 0; kind < 8u; kind++) {
    run_vm("upgradeStatus", g_sym.ws_upgrade_upgradeStatus, kind, 0u, 0u, 0u, NULL, 0u, 0);
    check_u64_eq("upgradeStatus", mk64(g_vm.r[0], g_vm.r[1]),
                 c_ws_upgrade_upgradeStatus((c_ws_upgrade_Upgrade)kind));
  }

  /* 5. Boundary HTTP/1.1 requests around the 4096-byte header/body limits. */
  {
    static uint8_t big[4200];
    static const char cl_over[] = "GET / HTTP/1.1\r\nHost: h\r\nContent-Length: 4097\r\n\r\n";
    const char *pre = "GET / HTTP/1.1\r\nHost: h\r\nX-Pad: ";
    size_t plen = strlen(pre);
    uint64_t bout[15];

    /* Exact 4096-byte finished header block -> accepted for handler (phase 3, code 0, hend 4096). */
    memcpy(big, pre, plen);
    memset(big + plen, 'a', 4096u - plen - 4u);
    memcpy(big + 4092u, "\r\n\r\n", 4u);
    muro_ref_reset();
    run_step_single_wire(big, 4096u, 4096u, 1000u, bout);
    check_expect_u64("boundary 4096 phase", bout[0], 3u);
    check_expect_u64("boundary 4096 code", bout[1], 0u);
    check_expect_u64("boundary 4096 span", bout[6], 2u);
    check_expect_u64("boundary 4096 hend", bout[11], 4096u);

    /* 4097-byte unfinished header block -> owed 431 (phase 1, span 2). */
    memset(big + plen, 'b', 4097u - plen);
    muro_ref_reset();
    run_step_single_wire(big, 4097u, 4096u, 1000u, bout);
    check_expect_u64("boundary 4097 header phase", bout[0], 1u);
    check_expect_u64("boundary 4097 header code", bout[1], 431u);
    check_expect_u64("boundary 4097 header span", bout[6], 2u);

    /* 4097-byte request line with space and no LF -> owed 414 (phase 1, span 2). */
    memcpy(big, "GET / ", 6u);
    memset(big + 6u, 'c', 4097u - 6u);
    muro_ref_reset();
    run_step_single_wire(big, 4097u, 4096u, 1000u, bout);
    check_expect_u64("boundary 4097 uri phase", bout[0], 1u);
    check_expect_u64("boundary 4097 uri code", bout[1], 414u);
    check_expect_u64("boundary 4097 uri span", bout[6], 2u);

    /* Declared Content-Length one byte past 4096 -> owed 413 (phase 1, span 2). */
    muro_ref_reset();
    run_step_single_wire((const uint8_t *)cl_over, sizeof cl_over - 1u, 4096u, 1000u, bout);
    check_expect_u64("boundary 4097 body phase", bout[0], 1u);
    check_expect_u64("boundary 4097 body code", bout[1], 413u);
    check_expect_u64("boundary 4097 body span", bout[6], 2u);
  }
}

static uint64_t xorshift64(uint64_t *s) {
  uint64_t x = *s;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  *s = x;
  return x;
}

static void run_corpus_file(const char *path) {
  FILE *fp = fopen(path, "rb");
  long n;
  uint8_t *buf;
  if (!fp) {
    fprintf(stderr, "DIFF FAIL: cannot open corpus file %s\n", path);
    abort();
  }
  fseek(fp, 0, SEEK_END);
  n = ftell(fp);
  fseek(fp, 0, SEEK_SET);
  if (n < 0 || n > 65536) {
    fclose(fp);
    return;
  }
  buf = malloc((size_t)(n ? n : 1));
  if (!buf) {
    fclose(fp);
    abort();
  }
  if (n > 0 && fread(buf, 1, (size_t)n, fp) != (size_t)n) {
    free(buf);
    fclose(fp);
    abort();
  }
  fclose(fp);
  run_one_input(buf, (size_t)n);
  free(buf);
}

int main(int argc, char **argv) {
  uint64_t rng = 0x9e3779b97f4a7c15ull;
  uint8_t scratch[512];
  unsigned long iters = 5000ul;
  unsigned long i;
  int a;

  init_once();
  run_exhaustive();

  for (a = 1; a < argc; a++) {
    if (strncmp(argv[a], "--iters=", 8) == 0) {
      iters = strtoul(argv[a] + 8, NULL, 10);
    } else {
      run_corpus_file(argv[a]);
    }
  }

  for (i = 0; i < iters; i++) {
    size_t len = (size_t)(xorshift64(&rng) % sizeof scratch);
    size_t j;
    for (j = 0; j < len; j++) {
      scratch[j] = (uint8_t)xorshift64(&rng);
    }
    /* Bias some inputs toward structured HTTP/WS bytes to hit deeper paths. */
    if ((i & 3u) == 0u && len > 24u) {
      static const char *const templates[] = {
        "GET / HTTP/1.1\r\nHost: h\r\n\r\n",
        "GET http://h/a?b=1 HTTP/1.1\r\nHost: h\r\nExpect: 100-continue\r\nContent-Length: 4\r\n\r\nabcd",
        "POST /ws HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "GET / HTTP/1.0\r\nConnection: keep-alive\r\nContent-Length: 4097\r\n\r\n"
      };
      const char *t = templates[(i >> 2) & 3u];
      size_t tn = strlen(t);
      uint8_t mode = ((i >> 4) & 1u) ? 6u : 0u; /* mode 0 or raw mode 6 */
      size_t hdr = (mode == 0u) ? 3u : 1u;
      scratch[0] = mode;
      if (hdr + tn <= len) {
        size_t m, nmut = 1u + (size_t)(xorshift64(&rng) % 3u);
        memcpy(scratch + hdr, t, tn);
        /* Mutate 1..3 bytes in the template. */
        for (m = 0; m < nmut; m++) {
          scratch[hdr + (size_t)(xorshift64(&rng) % tn)] ^=
              (uint8_t)(1u << (xorshift64(&rng) & 7u));
        }
      }
    }
    run_one_input(scratch, len);
  }

  printf("PASS diff-core: %" PRIu64 " Thumb calls (%" PRIu64 " instructions), peak stack %u / %u bytes\n",
         g_total_calls, g_total_steps, g_peak_stack, THUMB_STACK_SIZE);
  thumb_img_free(&g_img);
  return 0;
}

#endif
