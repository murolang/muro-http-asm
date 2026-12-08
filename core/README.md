# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` (emitted, not linked) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book; linked) |
| `ws_utf8.s` | `priv/muro/ws/utf8.muro` (linked) |
| `ws_frame.s` | `priv/muro/ws/frame.muro` (linked) |
| `ws_upgrade.s` | `priv/muro/ws/upgrade.muro` (linked) |

Muro: 0.27.4 (the Hex release), commit `c09c240b41448289c21655e1573032f584310357`, tag `v0.27.4`.

muro-http: commit `6727eec85056d1860becc31d29cd798ec0a04797` (main after murolang/muro-http#87). The asm image replaces `limits.muro` so the header block limit and the buffered body limit are both 4096. `core/muro_limits.h` is that same pair, plus `MURO_WS_MAX_MESSAGE` (2048). `BUF_N` is the sum of the two HTTP limits. 2048 is the glue cap for one WebSocket frame and one reassembled message. It is not a book constant. The books receive it as `parseHead`'s `maxLen`. Four 4096-byte message buffers would overlap the 8 KiB stack reservation, so the cap is 2048.

`make` links `step.s` and the three WebSocket objects. The glue calls `stepFact` and `hand`, and the WebSocket entry points listed below. `request.s` stays as the request book emitted on its own. Linking it as well would duplicate the request-book symbols that `step.s` already defines. `conn.s` is not emitted. That book imports the request book too, and seven names mean different things in the step book (`moreAt`, `pipeTail`, `replyKeep`, `sawBad`, `sawClose`, `sawHttp10`, `sawPipe`).

`scripts/emit.sh` copies the three WebSocket books, drops every evidence declaration, and drops every run whose signature mentions `Nat`. A `Nat` in a run signature is outside the asm protocol fragment and makes the whole book `asm:scope`. The dropped runs are `headKindAt`, `headLen`, `headSize`, and `codeOk` in `frame.muro`, and `upgradeOf` in `upgrade.muro`. They are Nat wrappers for closed test equations, and nothing else calls them. The names inside the books are not renamed. The script stops if a dropped name is still referenced from code, or if the word `evidence` survives in a code line. `request.s` and `step.s` are emitted by the same script and stay byte-identical to this tree.

`has` is defined in both `ws_frame.s` and `step.s`. `hasToken` and `lower` are defined in both `ws_upgrade.s` and `step.s`. The types differ, so the symbols are not interchangeable, and the link does not use `-z muldefs`. After each WebSocket object is assembled, `scripts/localize-ws.py` runs `objcopy -L` on every global text symbol that is not an entry point in `scripts/keep-ws-utf8.txt`, `scripts/keep-ws-frame.txt`, or `scripts/keep-ws-upgrade.txt`. The names that stay global are `utf8Step`; `parseHead`, `opOf`, `isControl`, `fragFault`, `fragNext`, `fragTextual`, `closeKind`, `closeReply`, `codeProtocol`, `codeInvalid`, `codeTooBig`; and `upgradeCheck`, `upgradeStatus`, `isUpgrade`. `--keep-global-symbols` is not used. The literal pools are weak COMDAT (`muro_b_*`). That flag would localize their group signatures as well, and the linker would then discard a pool that the text still references when `step.s` has the same literal. Leaving the pools weak lets identical literals merge. `nm` on the linked image shows one global `has`, `hasToken`, and `lower`, each from `step.o`, and a local copy in the WebSocket object. The `bl` inside `isUpgrade` targets the local `hasToken`.

Slice results come back in r0/r1, which is not the AAPCS hidden-pointer return. `versionView`, `headerName`, and `headerValue` therefore go through trampolines in `glue/abi.s`. The WebSocket entry points the glue calls match AAPCS from C: a composite such as `Head` uses the hidden result pointer, and a U64 uses an even register pair.

The linked core is 77070 bytes. Header oversize is the book's split: 431 when the request line fits and the header block runs past the header limit, 414 when the first 4096 bytes contain a space and no line feed. The glue renders those statuses. It does not reimplement the scan.

The `gt16384` function in the emitted core keeps its old name, but it is not the 413 limit. It is `u64lt bodyLimit n` from the request book, and the step calls it from `streamed` and `streamedHs` to decide whether a declared body is one the host streams rather than buffers. The 413 decision is the step book's own policy (`policyHs`), which compares Content-Length with the `max` argument that the glue passes (`MURO_BODY_LIMIT`). This glue does not call `gt16384`.
