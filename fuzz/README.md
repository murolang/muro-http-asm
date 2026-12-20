# Differential testing and fuzzing of the emitted core

This directory hosts the M3 robustness harness: it executes the actual assembled Cortex-M0 Thumb ELF built from `core/*.s` (`build/core-harness.elf`) inside an ARMv6-M Thumb-1 interpreter (`thumb_vm.c`) and compares every result bit-for-bit against the C image emitted from the same `muro-http` books (`build/c-ref/`).

## Components

- `core.ld`: flat flash linker script (`0x00000000`, 512 KiB) linking `core/step.s`, `core/render.s`, `core/ws_utf8.s`, `core/ws_frame.s`, and `core/ws_upgrade.s` with all exported symbols preserved for symbol-table lookup.
- `thumb_vm.{h,c}`: self-contained ARMv6-M Thumb-1 + 32-bit `BL` interpreter and ELF32 loader. Enforces read-only flash, 4-byte/2-byte alignment, memory bounds, the 8 KiB Cortex-M stack reservation, step budgets, and `bkpt` trap detection (`muro_trap`). On Linux libFuzzer builds it also feeds Thumb branch-edge hits into `__libfuzzer_extra_counters`.
- `c_shim.{h,c}`: per-input bump arena (`muro__ALLOC`) for the C reference books, reset between inputs so ASan/LSan runs stay leak-free.
- `diff_core.c`: unified standalone (`-DDIFF_STANDALONE`) and libFuzzer (`LLVMFuzzerTestOneInput`) differential harness covering all five linked books:
  - `core/step.s`: `stepFact`, `hand`, `methodView`, `pathView`, `versionView`, `headerCount`, `headerName`, `headerValue`, `nameEq`, `framedEndAt` (single requests, multi-step connection scripts, 4096-byte boundary tests).
  - `core/render.s`: `httpRender`, `httpHead`, `httpChunked`, `httpDelim`, `httpChunk`, `httpCode`, `httpCL`, `httpDeclared`, `httpMalformed`, `httpInternal`, `httpNotImplemented`, `httpTooLarge`, `httpExpect`, `httpContinue`, plus exact-capacity overflow trap checks (`cap == len - 1` must trap with `bkpt #0`, `cap == len` must succeed).
  - `core/ws_utf8.s`: exhaustive `byteClass` and `utf8Step` (all 9 × 256 pairs), plus `utf8Feed` and `utf8Check`.
  - `core/ws_frame.s`: `parseHead` (server and client roles, varied caps), `opOf`, `isControl`, `fragFault`, `fragNext`, `fragTextual`, `closeKind`, `closeReply`, and code constants.
  - `core/ws_upgrade.s`: `isUpgrade`, `upgradeCheck`, `upgradeStatus`.
- `corpus/`: seed inputs spanning all seven harness dispatch modes.

## Running locally

Emit the matching C reference books (at the same 4096/4096 `limits.muro` as `core/*.s`):

```sh
MURO_SRC=../muro MURO_HTTP=../muro-http MIX_ENV=dev make c-ref
```

Run the deterministic exhaustive + corpus + seeded PRNG differential suite:

```sh
make diff-test
```

Run coverage-guided libFuzzer with ASan + UBSan (pass `FUZZ_CC=/opt/homebrew/opt/llvm/bin/clang` on macOS if Apple clang lacks libFuzzer, or `FUZZ_CC=clang-18` on Ubuntu):

```sh
make fuzz-smoke FUZZ_CC=clang-18 FUZZ_TIME=30
```
