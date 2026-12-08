# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` |
| `conn.s` | `priv/muro/http/conn.muro` (imports the request book) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book) |

Muro: 0.27.4 (the Hex release), commit `c09c240b41448289c21655e1573032f584310357`, tag `v0.27.4`.

muro-http: commit `6727eec85056d1860becc31d29cd798ec0a04797` (main after murolang/muro-http#87). The asm image replaces `limits.muro` so the header block limit and the buffered body limit are both 4096. `core/muro_limits.h` is that same pair, and `BUF_N` is their sum.

`make` links `conn.s` only. The connection step is the M1 core: classify, the handler action, the 400 for a malformed request, and the 501 for a transfer coding the book does not implement. Linking `request.s` as well would duplicate those symbols. `conn.s` already contains them.

`step.s` emits and assembles, and it fits next to the connection image, but it is not part of the runnable image. `make size-step` links it before `conn.s` with `stepFact` kept live and applies the same flash, RAM, and heap limits. That is a size check only: both books define the request book's functions, and the first definition wins at link time, so `step.s` comes first and its copies of the shared names win, while `begin` and `step` are defined only in `conn.s`. This is a hybrid size check, not a bound on a wired image. The core grows from 43096 bytes to 71304, and flash on the reference toolchain (clang-18) is 108200 bytes, 22872 under the 128 KiB region. CI runs the check. The glue does not call the step yet. Header oversize therefore follows the connection step, which reports that case as malformed (origin 1, response 400). The 431 and 414 split lives in `step.muro` and is not copied into the C glue.
