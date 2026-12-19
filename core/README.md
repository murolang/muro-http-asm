# Emitted core

These files are produced by `scripts/emit.sh`. Do not edit them by hand.

| File | Book |
| --- | --- |
| `request.s` | `priv/muro/http/request.muro` (emitted, not linked) |
| `step.s` | `priv/muro/http/step.muro` (imports the request book; linked) |
| `render.s` | `priv/muro/http/render.muro` (linked) |
| `ws_utf8.s` | `priv/muro/ws/utf8.muro` (linked) |
| `ws_frame.s` | `priv/muro/ws/frame.muro` (linked) |
| `ws_upgrade.s` | `priv/muro/ws/upgrade.muro` (linked) |

Muro: 0.28.18, commit `2cba9291994e3cbfc58c2b9edb264ce2ea132d40`.

muro-http: commit `4206e7230f021bedd8e955e171a3772bf58bfec2` (0.3.5, main after murolang/muro-http#104). The asm image replaces `limits.muro` so the header block limit and the buffered body limit are both 4096. `core/muro_limits.h` is that same pair, plus `MURO_WS_MAX_MESSAGE` (2048). `BUF_N` is the sum of the two HTTP limits. 2048 is the glue cap for one WebSocket frame and one reassembled message. It is not a book constant. The books receive it as `parseHead`'s `maxLen`. Four 4096-byte message buffers would overlap the 8 KiB stack reservation, so the cap is 2048.

`make` links `step.s`, `render.s`, and the three WebSocket objects. The glue calls `stepFact` and `hand`, the response builders in `render.s` (`httpRender`, `httpMalformed`, `httpInternal`, `httpNotImplemented`, `httpTooLarge`, `httpExpect`, `httpContinue`), and the WebSocket entry points listed below. `request.s` stays as the request book emitted on its own. Linking it as well would duplicate the request-book symbols that `step.s` already defines. `conn.s` is not emitted. That book imports the request book too, and seven names mean different things in the step book (`moreAt`, `pipeTail`, `replyKeep`, `sawBad`, `sawClose`, `sawHttp10`, `sawPipe`).

`scripts/emit.sh` copies the three WebSocket books, drops every evidence declaration, and emits each with `--asm-skip-unsupported` and its own `--asm-prefix`. A run outside the asm fragment is left out of the `.s` with a `@ skipped:` comment, and Muro refuses the book if an emitted run calls one. The runs left out are `headKindAt`, `headLen`, `headSize`, and `codeOk` in `frame.muro`, and `upgradeOf` in `upgrade.muro`. They are Nat wrappers for closed test equations. The script stops if the word `evidence` survives in a code line. `request.s`, `step.s`, and `render.s` are emitted by the same script, with no prefix, and stay byte-identical to this tree. `render.s` exports `http*` symbols that do not collide with `step.s`; its internal helpers are local and its byte-literal pools merge with the other objects via weak COMDAT.

`has`, `hasToken`, and `lower` are defined in `step.s` and, with different types, in the WebSocket books. Each WebSocket book is emitted with its own prefix, `ws_utf8_`, `ws_frame_`, or `ws_upgrade_`, so every symbol and local label it defines carries that prefix, except the symbols it declares `.weak`, and the objects link next to `step.o` with no renaming step and no `-z muldefs`. Muro 0.27.5 leaves exactly those weak symbols unprefixed by design. The glue calls the prefixed entry points: `ws_utf8_utf8Step`; `ws_frame_parseHead`, `ws_frame_opOf`, `ws_frame_isControl`, `ws_frame_fragFault`, `ws_frame_fragNext`, `ws_frame_fragTextual`, `ws_frame_closeKind`, `ws_frame_closeReply`, `ws_frame_codeProtocol`, `ws_frame_codeInvalid`, `ws_frame_codeTooBig`; and `ws_upgrade_upgradeCheck`, `ws_upgrade_upgradeStatus`, `ws_upgrade_isUpgrade`. The weak symbols are the byte-literal pools, `muro_b_` followed by the 64 hex digits of the SHA-256 of the literal's bytes, and `muro_empty_bytes`, the one-byte empty view. Because they keep their names under a prefix, and the same bytes give the same name in every object, identical literals in `step.s` and a WebSocket book merge into one copy.

Slice results come back in r0/r1, which is not the AAPCS hidden-pointer return. `versionView`, `headerName`, `headerValue`, and the response builders in `render.s` (`muro_call_render_date` and `muro_call_http_render`) therefore go through trampolines in `glue/abi.s`. Each `render.s` entry point that reaches byte concatenation takes a caller-provided output slice `(out_p, out_cap)` in `r0`/`r1`, writes left to right into that monotonic scratch buffer, and returns the written slice `(res_p, res_n)` in `r0`/`r1`. The WebSocket entry points the glue calls match AAPCS from C: a composite such as `Head` uses the hidden result pointer, and a U64 uses an even register pair.

The linked core is 75683 bytes. Header oversize is the book's split: 431 when the request line fits and the header block runs past the header limit, 414 when the first 4096 bytes contain a space and no line feed. `render.s` builds the wire bytes for those responses and for every other HTTP/1.1 response this image sends. The glue does not reimplement the scan or hardcode HTTP/1.1 response strings.

The `gt16384` function in the emitted core keeps its old name, but it is not the 413 limit. It is `u64lt bodyLimit n` from the request book, and the step calls it from `streamed` and `streamedHs` to decide whether a declared body is one the host streams rather than buffers. The 413 decision is the step book's own policy (`policyHs`), which compares Content-Length with the `max` argument that the glue passes (`MURO_BODY_LIMIT`). This glue does not call `gt16384`.
