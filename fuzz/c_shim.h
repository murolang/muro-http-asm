#ifndef FUZZ_C_SHIM_H
#define FUZZ_C_SHIM_H

#include <stddef.h>

void *muro_ref_alloc(size_t n);
void muro_ref_reset(void);

#define muro__ALLOC(n) muro_ref_alloc(n)

#endif
