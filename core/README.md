# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` (emitted, not linked) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book; this is the linked core) |

Muro: 0.27.4 (the Hex release), commit `c09c240b41448289c21655e1573032f584310357`, tag `v0.27.4`.

muro-http: commit `6727eec85056d1860becc31d29cd798ec0a04797` (main after murolang/muro-http#87). The asm image replaces `limits.muro` so the header block limit and the buffered body limit are both 4096. `core/muro_limits.h` is that same pair, and `BUF_N` is their sum.

`make` links `step.s` only. The glue calls `stepFact` and `hand`. `request.s` stays as the request book emitted on its own. Linking it as well would duplicate the request-book symbols that `step.s` already defines. `conn.s` is not emitted. That book imports the request book too, and seven names mean different things in the step book (`moreAt`, `pipeTail`, `replyKeep`, `sawBad`, `sawClose`, `sawHttp10`, `sawPipe`).

The linked core is 63492 bytes. Header oversize is the book's split: 431 when the request line fits and the header block runs past the header limit, 414 when the first 4096 bytes contain a space and no line feed. The glue renders those statuses. It does not reimplement the scan.

The `gt16384` function in the emitted core keeps its old name, but it is not the 413 limit. It is `u64lt bodyLimit n` from the request book, and the step calls it from `streamed` and `streamedHs` to decide whether a declared body is one the host streams rather than buffers. The 413 decision is the step book's own policy (`policyHs`), which compares Content-Length with the `max` argument that the glue passes (`MURO_BODY_LIMIT`). This glue does not call `gt16384`.
