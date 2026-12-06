# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` |
| `conn.s` | `priv/muro/http/conn.muro` (imports the request book) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book) |

Muro: 0.26.14, commit `e2223ffcf06a106841d240d85f9975762b9e5a53`, branch `asm-step-size`. That branch is not a release. It lowers `divi` / `remi` and flat single-constructor boxed data, and it shares byte literals and caches a far frame address. A released Muro does not emit these books yet.

muro-http: commit `d2bb6a59fe3c96bfd78073ba03ea0ff11af9bbbc`. The asm image replaces `limits.muro` so the header block limit and the buffered body limit are both 4096. `core/muro_limits.h` is that same pair, and `BUF_N` is their sum.

`make` links `conn.s` only. The connection step is the M1 core: classify, the handler action, the 400 for a malformed request, and the 501 for a transfer coding the book does not implement. Linking `request.s` as well would duplicate those symbols. `conn.s` already contains them.

`step.s` emits and assembles. It is not linked. A garbage-collected link of `stepFact` is 94065 bytes, of which 153 are rodata. Placed on the connection image, the new text is 33820 bytes from `step.s` and 17820 bytes of `conn.s` functions that the connection entry does not reach. That is 51648 bytes past the connection image, and the 128 KiB flash region overflows by 13936. Header oversize therefore follows the connection step, which reports that case as malformed (origin 1, response 400). The 431 and 414 split lives in `step.muro` and is not copied into the C glue.
