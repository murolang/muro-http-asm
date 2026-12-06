# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` |
| `conn.s` | `priv/muro/http/conn.muro` (imports the request book) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book) |

Muro: 0.26.9, commit `54429708e8c23dd43d9dadded16f12ba880042da`, branch `asm-div-boxed`. That branch is not a release. It is the compiler that lowers `divi` / `remi` and flat single-constructor boxed data. A released Muro does not emit these books yet.

muro-http: commit `7fe8f72a6c1f848dff6341109285dbb2f043ee32`.

`make` links `conn.s` only. The connection step is the M1 core: classify, the handler action, the 400 for a malformed request, and the 501 for a transfer coding the book does not implement. Linking `request.s` as well would duplicate those symbols. `conn.s` already contains them.

`step.s` emits and assembles. It is not linked. The reachable text of `stepFact` is 157459 bytes, which is already over the 128 KiB flash hard limit before lwIP. Header oversize therefore follows the connection step, which reports that case as malformed (origin 1, response 400). The 431 / 414 split lives in `step.muro` and is not copied into the C glue.
