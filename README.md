# muro-http-asm

A verified HTTP/1.1 and WebSocket server for Cortex-M, with no heap.

The protocol logic is emitted as Cortex-M Thumb assembly by Muro's `--backend asm` from the same checked books that drive [muro-http](https://github.com/murolang/muro-http). A small C layer moves bytes between that core and lwIP. Every buffer is sized at build time.

This image serves HTTP/1.1, and RFC 6455 on `/ws`, on QEMU (`mps2-an385`) and builds a zero-SDK drag-and-drop `.uf2` for the **W5500-EVB-Pico** (RP2040 Cortex-M0+ + W5500 SPI0 MACRAW; built and host-verified in CI, not yet tested on physical hardware).

## Status

The image runs on QEMU `mps2-an385` (Cortex-M3, LAN9118). `make test` boots the image and checks:

- `GET /` returns 200, body `hello`, `Date`, `Content-Length: 5`, `Connection: keep-alive`
- an unknown path returns 404
- a malformed request returns 400 (`malformed`)
- `POST /` returns 501 (`unimplemented`)
- `Content-Length` above the buffered body limit returns 413 (`too large`), and the body is not read
- a `GET` with `Content-Length` equal to the buffered body limit and that body returns 200, and a second request on the same connection returns 200
- three `GET /` responses share one TCP connection
- one `GET /` sent a byte at a time returns a single 200
- three pipelined `GET /` requests return three 200 responses, in order
- a pipelined 404 between two `GET /` requests returns 200, then 404, then the connection closes
- a finished header block of exactly the header limit returns 200
- `POST /` with `Expect: 100-continue` and the body sent later returns an interim `100 Continue`, then 501 with `Connection: close`; the same request with the body sent together with the headers returns 501 with no interim
- `GET /` with `Content-Length: 3` and `Expect: 100-continue`, body sent later, returns an interim `100 Continue`, then 200, and a pipelined `GET /` after the body returns 200 on the same connection
- `GET /` with `Content-Length: 3` and `Expect: 100-continue`, with the body and a pipelined `GET /` sent together with the headers, returns two 200 responses on the same connection
- `GET /` with an unsupported `Expect` value returns 417 (`expectation`) with `Connection: close`
- a request line longer than the header limit, with a space and no line feed in that window, returns 414 (`uri too long`) with `Connection: close`, then a new connection returns 200 and keep-alive still works
- a request line that fits, with a header block one byte past the header limit and no blank line, returns 431 (`header fields`) with `Connection: close`, then a new connection returns 200 and keep-alive still works
- more bytes than the receive buffer on one connection returns 431 with `Connection: close`, and the next `GET /` returns 200
- exact wire bytes from `render.s` match the book for 200 (keep-alive and close), 404, 400, 413, 414, 417, 426, 431, 501, and 100 Continue
- absolute-form `http://` request targets (root, empty path normalized to `/`, empty `Host`, unknown path 404, and rejected userinfo 400) follow `muro-http` 0.3.5
- four simultaneous keep-alive connections are all served, and a fifth is aborted
- the LAN9118 receive plan drops a short, failed, or oversized frame and still counts every FIFO word
- `GET /ws` with no upgrade header stays ordinary HTTP (404)
- an HTTP/1.1 WebSocket upgrade on `/ws` returns 101 with the RFC 6455 accept value, echoes text and binary, answers ping, completes a close, and refuses a bad frame with the book's close code

`make` links `step.s`, `render.s`, and the three WebSocket books (`ws_utf8.s`, `ws_frame.s`, `ws_upgrade.s`). `step.s` is the one-step for an HTTP/1.1 connection: classify, keep-alive, a pipelined tail, 400, 413, 414, 417, 431, and 501, plus the idle deadline. The glue drives `stepFact` and reports the handler result through `hand`. `render.s` writes every HTTP/1.1 response into a caller-provided scratch buffer using Muro's `bytesCat` lowering (murolang/muro#399). `request.s` is emitted and left unlinked. It is the request book on its own, and linking it beside `step.s` would define those symbols twice. `conn.s` is not emitted. It imports the same request book, and seven names mean different things there (`moreAt`, `pipeTail`, `replyKeep`, `sawBad`, `sawClose`, `sawHttp10`, `sawPipe`).

The glue sends fact `now` when the wake stored by the book is due. The idle budget is 30000 ms. The clock is the systick millisecond counter, sampled from the TCP poll. The glue extends that 32-bit counter to 64 bits, so the U64 deadline the book returns stays correct across the 49.7-day wrap.

Four connections, each with an 8192 byte receive buffer (`core/muro_limits.h`). The emitted books use a header block limit of 4096 and a buffered body limit of 4096, and the buffer is the sum of those two. A finished header of 4096 bytes is still legal. A request line with no line feed in the first 4096 bytes, when that window contains a space, is 414. A request line that fits, with a header block past 4096 and no blank line, is 431. A declared body of 4096 stays buffered, and one byte past it is 413, decided by the book (`max` is the body limit). Four buffers are 32768 bytes, the same receive storage as the earlier single buffer. A fifth simultaneous connection is aborted. Bytes that do not fit are dropped, and the book's peer-closed fact closes an unfinished request that was not already a status.

GET is the method this image serves. The step book chooses keep-alive, the protocol statuses, and the 501 for a method or transfer coding it does not implement. The glue chooses 200, 404, and 501 for any other known method, and passes that choice to `hand`. Every HTTP/1.1 response on the wire comes from `render.s`: `httpMalformed` (400), `httpInternal` (500), `httpNotImplemented` (501), `httpTooLarge` (413), `httpExpect` (417), `httpContinue` (100), and `httpRender` (200, 404, 414, 426 with `Sec-WebSocket-Version: 13`, and 431). This board has no RTC, so the glue passes the epoch IMF-fixdate (`Thu, 01 Jan 1970 00:00:00 GMT`, the same clockless fallback `muro-http` uses). `render.s` writes into a shared 768-byte static scratch buffer (`render_buf`), which covers the emitted worst-case bounds (`httpCode` at most 210 bytes, `httpCL` at most 248 bytes, plus the status line, date, and joined output), and the glue copies the returned slice into the connection's 192-byte response buffer (`dyn`) before draining it.

## WebSocket

`GET /ws` upgrades when the request asks for WebSocket. The same path with no upgrade header stays plain HTTP, so GET answers 404. There is no subprotocol and no extension. One limit, `MURO_WS_MAX_MESSAGE` in `core/muro_limits.h`, covers both one frame and one reassembled message. It is 2048. A larger frame is close code 1009 as soon as the header is parsed, and the payload is not stored. 2048 is the size that leaves the 8 KiB stack reservation clear of `.bss`. Four 4096-byte message buffers do not.

The books decide the protocol:

- `upgrade.muro` (`isUpgrade`, `upgradeCheck`, `upgradeStatus`) decides the opening handshake, including method, HTTP version, host, the version token, and the key. It returns the verdict and its status, 101, 400, or 426. The 400 and 426 responses are rendered by `render.s` (`httpMalformed` and `httpRender` with `Sec-WebSocket-Version: 13`). The 101 Switching Protocols headers and the accept value are built in the glue.
- `frame.muro` (`parseHead` in the server role, `opOf`, `isControl`, `fragFault`, `fragNext`, `fragTextual`, `closeKind`, `closeReply`, and the code helpers `codeProtocol`, `codeInvalid`, `codeTooBig`) decides every frame header: client frames must be masked, RSV, reserved opcodes, control FIN, the 125-octet control limit, minimal lengths, the frame cap, continuation with no message, interleaving, and the Close payload including the echoed status.
- `utf8.muro` (`utf8Step`) decides text messages and close reasons (1007). The state is carried across fragments and across a frame that arrives in pieces. An ASCII byte keeps the accept state.

Close codes: the number sent for a bad header is the one `parseHead` returned. 1002, 1007, and 1009 sent for a fragmentation fault, a UTF-8 reject, a reassembled message over the cap, or a glue sanity check come from the book's `codeProtocol`, `codeInvalid`, and `codeTooBig`, and the echoed status comes from `closeReply`. The glue decides when to send them in the places the books do not return a verdict: the sum of a continuation and the message already buffered, and a header the glue cannot apply. The sum is refused from the continuation header, so the payload does not have to be in the buffer yet. A message of 2048 bytes is echoed, including two fragments of 1024. One byte past that, a later write, a binary message, and three fragments are Close 1009. The one code with no book source is 1001, sent on idle. `frame.muro` names 1000, 1002, 1007, and 1009 only, so 1001 is a literal in the glue.

The glue joins repeated header lines with a comma, computes `Sec-WebSocket-Accept` (SHA-1 of the key plus the RFC GUID, then base64, with no heap and no tables in RAM), unmasks in place, copies a fragmented payload into the per-connection message buffer, and encodes unmasked server frames with FIN set. A failed `parseHead` does not return the payload length, so the glue reads that length off the wire in order to discard the payload. After the 101 has been queued the connection leaves the HTTP step book. Bytes already in the buffer after the request are the first WebSocket input. Text and binary are each echoed as one frame with the same opcode. Ping is answered with pong and the same payload. An unsolicited pong is ignored.

A protocol error sends Close with the book's code, then stops reading and waits up to 2000 ms for the peer Close before closing TCP. A peer Close — valid or invalid — is answered with the status the book chooses, and TCP closes immediately after that frame is written. The server closes first. Idle for 30000 ms after the upgrade sends Close 1001 with no reason body, then uses that same peer-close wait. A peer TCP close while the WebSocket is open closes the socket and sends no Close frame. `make test` checks the idle Close 1001 on the wire by waiting out the 30 s idle budget on an idle connection, and checks that a text frame restarts that budget. `tcp_sndbuf` backpressure never drops or reorders bytes. A short write resumes from the same offset after `tcp_sent`. The four-connection limit and the aborted fifth connection are unchanged.

## Build and run

Install `clang`, `binutils-arm-none-eabi`, `qemu-system-arm`, `curl`, and `python3`. There is no `arm-none-eabi-gcc` and no libc. The board layer supplies `memcpy`, `memset`, `memmove`, `memcmp`, `strlen`, `strcmp`, `strncmp`, and `atoi`, plus the `__aeabi_memcpy`, `__aeabi_memset`, `__aeabi_memmove`, and `__aeabi_memclr` helpers (and the 4-byte and 8-byte forms). Headers under `board/include` stand in for the freestanding C headers, so the build does not depend on the compiler resource directory.

```
make
make run
make test
make autobahn
make size
```

For the **W5500-EVB-Pico** target (RP2040 + W5500 SPI0 MACRAW, built and host-verified but not yet tested on physical hardware; DHCP by default with build-time static IP override; pass a unique `MAC=` if more than one board shares a LAN; see `board/w5500-evb-pico/README.md`):

```
make pico
make test-pico
make pico STATIC_IP=1 IP=192.168.1.50 MASK=255.255.255.0 GW=192.168.1.1
```

For host-side differential testing and coverage-guided fuzzing of the assembled Cortex-M0 ELF (`core/*.s`) against the C image of the same books (see `fuzz/README.md`):

```
MURO_SRC=../muro MURO_HTTP=../muro-http MIX_ENV=dev make c-ref
make diff-test
make fuzz-smoke FUZZ_CC=clang-18 FUZZ_TIME=30
```

`PORT` defaults to 18080. `make run` starts:

```
qemu-system-arm -M mps2-an385 -nographic -kernel build/http.elf \
  -nic user,mac=52:54:00:12:34:56,hostfwd=tcp:127.0.0.1:18080-:80
```

The serial console prints `ready` when the interface is up. The guest address is 10.0.2.15/24, gateway 10.0.2.2. The guest listens on port 80.

Regenerating `core/*.s` needs the Muro and muro-http commits in `core/README.md`:

```
MURO_SRC=../muro MURO_HTTP=../muro-http MIX_ENV=dev sh scripts/emit.sh
```

`MIX_ENV=dev` is the env those files were emitted with. The defaults are a Muro checkout and a muro-http checkout next to this repo.

## What is verified, and what is trusted

`make test` on QEMU checks boot, the UART line `ready`, the HTTP responses above, a split request, pipelined requests, a header at the limit, a 414 target, a 431 header block, a request that fills the receive buffer, keep-alive, four simultaneous connections and a fifth that is aborted (reset), the WebSocket cases on `/ws` (handshake, echo, fragmentation, a UTF-8 sequence split across fragments and across TCP writes, ping, close, every length form, the bad-frame close codes, a continuation that carries the open message past 2048, the idle Close 1001, the idle restart after a text frame, and sub-second prompt echo/close regressions), the LAN9118 word-count plan, and the size report. `make autobahn` runs the 240-case Autobahn|Testsuite subset within the 2048-byte static cap (`1.*` through `8.*`, excluding the 64 KiB+ `1.1.6`–`1.1.8` and `1.2.6`–`1.2.8` frames) against the QEMU image. `make diff-test` and `make fuzz-smoke` assemble `core/*.s` into a Cortex-M0 ELF, execute it in an ARMv6-M Thumb-1 interpreter (`fuzz/thumb_vm.c`) with 8 KiB stack and alignment enforcement, and differentially verify all five linked books (`step.s`, `render.s`, `ws_utf8.s`, `ws_frame.s`, `ws_upgrade.s`) bit-for-bit against the C image of the same books at the same 4096/4096 limits. The size report fails the build when flash exceeds 128 KiB, static RAM exceeds 64 KiB, the painted stack high-water exceeds the 8 KiB reservation, or `malloc`, `free`, `calloc`, `realloc`, or `sbrk` appear in the image. The unused reserved stack is the margin. Compiled C flash and the painted stack can vary with the compiler, so `make test` does not fail when the README size table disagrees with a local image. It prints a warning instead. The assembled `core/*.s` is compared exactly by the emit job.

`make test-pico` verifies the W5500-EVB-Pico ELF/UF2 image (`boot2` MPEG-2 CRC-32, ARMv6-M attributes, UF2 block layout), exercises `board/w5500-evb-pico/w5500_core.c` against a byte-level W5500 SPI slave emulator, checks `aeabi_div.s` in `fuzz/thumb_vm.c`, and enforces the 128 KiB flash, 64 KiB static RAM, and 0 heap caps via `make size-pico` (the 8 KiB stack reservation is enforced at link time and painted at runtime on hardware, not measured in CI).

Trusted on this image: the Muro asm emitter (differentially fuzzed against the C image in CI, not yet machine-proved), lwIP 2.2.1, the LAN9118 driver against QEMU's model, the CMSDK UART, and the W5500-EVB-Pico RP2040/W5500 board layer (host-tested, not yet run on physical hardware). The books are checked in the Muro toolchain. This tree runs the emitted assembly.

## Size

From the clang-18 image that CI builds on Ubuntu 24.04. Totals come from `arm-none-eabi-size`. Component rows are summed from input sections in the linker map, so they are approximate: the merged string pool is charged to the first object the map names (board), and alignment fill and the `.data` image are not in any row. Depending on the toolchain the rows can land a few hundred bytes above or below the total. The total is the authoritative figure. CI checks this table with `--strict`. A local compiler can differ: compiled C flash and the painted stack move with the compiler. The assembled core should match.

| | bytes | KiB | budget |
| --- | ---: | ---: | --- |
| flash | 106416 | 103.9 | target 96 KiB, hard 128 KiB |
| RAM | 55484 | 54.2 | target 48 KiB, hard 64 KiB |
| stack high-water | 3624 | 3.5 | target 4 KiB, hard 8 KiB |
| heap | 0 | 0 | hard 0 |

| component | flash bytes | RAM bytes |
| --- | ---: | ---: |
| core (`step.s`, `render.s`, WebSocket books) | 75683 | 0 |
| glue | 9352 | 43528 |
| lwIP | 19519 | 10397 |
| board | 2176 | 1524 |

The linked core is 75683 bytes (73.9 KiB). The aim for the emitted core was under 32 KiB. On the clang-18 image, flash is 103.9 KiB, 8112 bytes over the 96 KiB aim and 24656 bytes under the 128 KiB hard cap. RAM is 54.2 KiB, 6332 bytes over the 48 KiB aim and 10052 bytes under the 64 KiB hard cap. The extra RAM is the per-connection WebSocket message buffer plus the shared scratch buffer for `render.s`. `scripts/size-report.sh --markdown` prints these tables from the current image. `scripts/size-report.sh --check-readme README.md` reports drift as a warning, including the linked-core sentence above and the same sentence in `core/README.md`. CI, on the pinned clang-18 toolchain, runs the same check with `--strict` and fails when the tables drift.

## Stack

The linker reserves 8 KiB (`_stack_limit = _stack_top - 8K`). The aim was 4 KiB. After `make test` the painted high-water on the clang-18 image is 3624 bytes, which is 472 bytes under that aim and inside the reservation. The mark includes a SysTick exception frame that lands at whatever depth the main loop has when the tick fires, so it moves by a few words between runs of the same image. The README check accepts a stack row within 64 bytes of the image. Startup fills the reserved range with `0xA5A5A5A5`. The high-water is the distance from the top down to the first word that still holds the pattern.

`clang -fstack-usage` on the C files tops out at 96 bytes (`tcp_write`). `pump` in the glue is 64. The read path reaches these book frames. The size is the pushed registers plus every prologue `sub sp`:

| function | frame bytes |
| --- | ---: |
| `stepFact` | 208 |
| `readFact` | 160 |
| `writeFact` | 168 |
| `onBuf` | 344 |
| `onBufHe` | 328 |
| `onBufScan` | 280 |
| `onStatus` | 248 |
| `hand` | 128 |
| `framedEndAt` | 232 |
| `httpRender` | 136 |
| `upgradeCheck` | 112 |
| `parseHead` | 112 |

`muro_call_step_fact` adds 136 bytes to marshal `stepFact`: 16 bytes of saved registers and 120 bytes of outgoing arguments. The result pointer is reloaded from its incoming stack slot, so the frame has no spill slot of its own. `muro_call_http_render` (72 bytes) and `muro_call_render_date` (16 bytes) run after `stepFact` returns and stay well shallower than the `stepFact` chain. `framedEndAt` runs in the glue before that call on a finished keep-alive write, so those two frames are not live together. The book calls `framedEndAt` again from `finishWrite`. The largest prologue in `step.s` is 568 bytes (`pipeTail` and `pipeAgain`). Those are book witnesses. They are not the server entry.

The reservation stays 8 KiB. The measured mark is the deepest chain that `make test` drives, not a bound on every chain, so shrinking the reservation is a separate change that needs a worst-case bound first.

## Layout

- `core/`: assembly emitted from the muro-http books
- `glue/`: fixed connection table, byte movement, render scratch buffer and ABI trampolines, and the WebSocket engine
- `board/`: shared freestanding C headers/memcpy/aeabi helpers (`board/include/`, `mem.c`, `aeabi.s`), QEMU `mps2-an385` board (`board/mps2-an385/`: vector table, 128 KiB/64 KiB linker script, UART, SysTick, LAN9118, lwipopts), and real-hardware `w5500-evb-pico` board (`board/w5500-evb-pico/`: RP2040 `boot2`, 125 MHz PLL, PL011 UART0, PL022 SPI0, W5500 MACRAW + DHCP/static IP, Cortex-M0+ division helpers)
- `third_party/lwip`: lwIP `STABLE-2_2_1_RELEASE` (`src/` and `COPYING`), `NO_SYS=1`, raw API, static pools (`lwippools.h`). On QEMU `mps2-an385`, ICMP and DHCP are off (`board/mps2-an385/lwipopts.h`). On `w5500-evb-pico`, ICMP and DHCP are on by default (`board/w5500-evb-pico/lwipopts.h`), and `STATIC_IP=1` compiles DHCP/UDP out. `TCP_OVERSIZE` is 0, so a write does not reserve a tail past its own bytes. lwIP assertions are compiled out. Out-of-order TCP segments stay queued.
- `fuzz/`: ARMv6-M Thumb-1 ELF runner (`thumb_vm.{h,c}`), differential harness & libFuzzer target (`diff_core.c`), linker script (`core.ld`), and seed corpus
- `scripts/`: emit, shared book staging (`stage-books.sh`), C-reference emit, QEMU, HTTP checks, Autobahn runner, RP2040 boot2/UF2 builders and host tests (`pad-boot2.py`, `elf2uf2.py`, `test-w5500.c`, `test-aeabi-div.c`, `test-rp2040-image.py`), size report

GitHub Actions on Ubuntu 24.04 runs five jobs:
1. `image`: builds with `CLANG=clang-18`, runs `make test` (host port 8080), records `make size`, and checks that the README size tables match the image (`--strict`).
2. `emit reproducibility`: checks out Muro `2cba9291994e3cbfc58c2b9edb264ce2ea132d40` (v0.28.18) and muro-http `4206e7230f021bedd8e955e171a3772bf58bfec2`, re-emits `core/*.s`, and requires an empty diff.
3. `Autobahn WebSocket subset`: builds with `CLANG=clang-18` and runs `make autobahn` (240 cases within the 2048-byte static cap).
4. `differential core fuzz`: emits the matching 4096/4096 C reference books, runs `make diff-test` with ASan + UBSan, and runs a 30 s coverage-guided libFuzzer differential smoke test (`make fuzz-smoke`) comparing the assembled Cortex-M0 ELF against the C image.
5. `W5500-EVB-Pico UF2 & host tests`: builds both DHCP and `STATIC_IP=1` RP2040 `.uf2` images with `CLANG=clang-18`, enforces the 128 KiB flash / 64 KiB RAM / 0 heap budget (`stack` is link-time reserved and not measured in CI), and runs `test-w5500`, `test-aeabi-div`, and `test-rp2040-image.py`.

## License

MIT. See [LICENSE](LICENSE). lwIP keeps its own `COPYING`.
