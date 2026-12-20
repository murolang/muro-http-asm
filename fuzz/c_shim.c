#include "c_shim.h"

#include <stdio.h>
#include <stdlib.h>

/* Per-input bump arena for the C reference books. Reset between fuzz inputs
   so differential runs stay fast and free of leaks under ASan/LSan. */
#define REF_ARENA_BYTES (4u * 1024u * 1024u)

static unsigned char ref_arena[REF_ARENA_BYTES] __attribute__((aligned(8)));
static size_t ref_used;

void *muro_ref_alloc(size_t n) {
  size_t aligned = (n + 7u) & ~(size_t)7u;
  if (aligned < n || ref_used > REF_ARENA_BYTES - aligned) {
    fprintf(stderr, "fuzz: ref arena exhausted at %zu + %zu\n", ref_used, n);
    abort();
  }
  {
    void *p = ref_arena + ref_used;
    ref_used += aligned;
    return p;
  }
}

void muro_ref_reset(void) { ref_used = 0; }
