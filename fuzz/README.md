# Differential testing and fuzzing of the emitted core

This directory hosts the M3 robustness harness: it executes the actual assembled Cortex-M0 Thumb ELF built from `core/*.s` (`build/core-harness.elf`) inside an ARMv6-M Thumb-1 interpreter (`thumb_vm.c`) and compares every result bit-for-bit against the C image emitted from the same `muro-http` books (`build/c-ref/`).

## Components

- `core.ld`: flat flash linker script (`0x00000000`, 512 KiB) linking `core/step.s`, `core/render.s`, `core/ws_utf8.s`, `core/ws_frame.s`, and `core/ws_upgrade.s` with all exported symbols preserved for symbol-table lookup.
- `thumb_vm.{h,c}`: self-contained ARMv6-M Thumb-1 + 32-bit `BL` interpreter and ELF32 loader. Enforces read-only flash, 4-byte/2-byte alignment, memory bounds, Thumb-bit requirements on `BX`/`BLX`/`POP {pc}`, the 8 KiB Cortex-M stack reservation on every `SP` update, step budgets, and `bkpt` trap detection (`muro_trap`). On Linux libFuzzer builds it also feeds Thumb branch-edge hits into `__libfuzzer_extra_counters`.
- `c_shim.{h,c}`: per-input bump arena (`muro__ALLOC`) for the C reference books, reset between inputs so ASan/LSan runs stay leak-free.
- `diff_core.c`: unified standalone (`-DDIFF_STANDALONE`) and libFuzzer (`LLVMFuzzerTestOneInput`) differential harness. Poisons the 56 KiB RAM arena with `0xA5` on every reset, flanks output buffers with 16-byte `0x5A` guards, and verifies every input slice is unchanged after each call so skipped writes, input mutations, or in-arena overflows fail immediately. Covers all five linked books:
  - `core/step.s`: `stepFact`, `hand`, `methodView`, `pathView`, `versionView`, `headerCount`, `headerName`, `headerValue`, `nameEq`, `framedEndAt` (single requests, multi-step connection scripts, raw HTTP mode, and asserted 4096/431/414/413 boundary tests).
  - `core/render.s`: `httpRender`, `httpHead`, `httpChunked`, `httpDelim`, `httpChunk`, `httpCode`, `httpCL`, `httpDeclared`, `httpMalformed`, `httpInternal`, `httpNotImplemented`, `httpTooLarge`, `httpExpect`, `httpContinue`, plus exact-capacity overflow trap checks (`cap == len - 1` must trap with `bkpt #0` without corrupting post-guards, `cap == len` must succeed without corrupting post-guards).
  - `core/ws_utf8.s`: exhaustive `byteClass` and `utf8Step` (all 9 × 256 pairs), plus `utf8Feed` and `utf8Check`.
  - `core/ws_frame.s`: `parseHead` (server and client roles, varied caps), `opOf`, `isControl`, `fragFault`, `fragNext`, `fragTextual`, `closeKind`, `closeReply`, and code constants.
  - `core/ws_upgrade.s`: `isUpgrade`, `upgradeCheck`, `upgradeStatus`.
- `corpus/`: seed inputs spanning all seven harness dispatch modes.

## Running locally

Emit the matching C reference books via `mix muro.emit --backend c` (using the limits from `core/muro_limits.h` via `scripts/stage-books.sh`; ensure `mix deps.get && mix compile` has been run in `MURO_SRC` if its dependencies are not yet fetched):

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
