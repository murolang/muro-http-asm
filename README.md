# muro-http-asm

A verified HTTP/1.1 server for Cortex-M, with no heap.

The protocol logic is emitted as Cortex-M Thumb assembly by Muro's `--backend asm` from the same checked books that drive [muro-http](https://github.com/murolang/muro-http). A small C layer moves bytes between that core and lwIP. Every buffer is sized at build time.

WebSocket comes later. This milestone serves HTTP/1.1 on QEMU.

## Status

M1 runs on QEMU `mps2-an385` (Cortex-M3, LAN9118). `make test` boots the image and checks:

- `GET /` returns 200, body `hello`, `Content-Length: 5`, `Connection: keep-alive`
- an unknown path returns 404
- a malformed request returns 400
- `POST /` returns 501
- `Content-Length` above the buffered body limit returns 413, and the body is not read
- a `GET` with `Content-Length` equal to the buffered body limit and that body returns 200, and a second request on the same connection returns 200
- three `GET /` responses share one TCP connection
- one `GET /` sent a byte at a time returns a single 200
- three pipelined `GET /` requests return three 200 responses, in order
- a pipelined 404 between two `GET /` requests returns 200, then 404, then the connection closes
- a finished header block of exactly the header limit returns 200
- an unfinished header block one byte past the header limit returns 400 with `Connection: close`, and the next `GET /` returns 200
- more bytes than the receive buffer on one connection returns 400 with `Connection: close`, and the next `GET /` returns 200
- four simultaneous keep-alive connections are all served, and a fifth is aborted
- the LAN9118 receive plan drops a short, failed, or oversized frame and still counts every FIFO word

`make` links `conn.s`. `request.s` and `step.s` are in the tree because they emit and assemble. `step.s` stays out of the runnable image, and `make size-step` shows that it fits. That target links `step.s` before `conn.s` with `stepFact` kept live. Both books define the request book's functions, and the first definition wins, so `step.s` comes first and its copies of the shared names win, while `begin` and `step` are defined only in `conn.s`. This is a hybrid size check, not a bound on a wired image. In that link the core is 71304 bytes against 43096 for the connection image, and flash on clang-18 is 108200 bytes, 22872 under the 128 KiB region. CI runs that check. A header block the connection step calls malformed is answered 400 (origin 1). The 431 and 414 split stays in `step.muro`. The C glue does not reimplement it.

The glue sends no idle ticks. A tick in the read or idle phase shuts the connection, so this image leaves that event unused.

Four connections, each with an 8192 byte receive buffer (`core/muro_limits.h`). The emitted books use a header block limit of 4096 and a buffered body limit of 4096, and the buffer is the sum of those two. A finished header of 4096 bytes is still legal. One byte past that is malformed. A declared body of 4096 stays buffered, and one byte past it is 413. Four buffers are 32768 bytes, the same receive storage as the earlier single buffer. A fifth simultaneous connection is aborted. Bytes that do not fit are dropped, and the book's end-of-input event closes an unfinished request that was not already a 400.

GET is the method this image serves. The status line stays in the glue until response bytes can be written into a caller buffer (murolang/muro#399). The book still chooses keep-alive, the 400, and the 501.

## Build and run

Install `clang`, `binutils-arm-none-eabi`, `qemu-system-arm`, `curl`, and `python3`. There is no `arm-none-eabi-gcc` and no libc. The board layer supplies `memcpy`, `memset`, `memmove`, `memcmp`, `strlen`, `strcmp`, `strncmp`, and `atoi`, plus the `__aeabi_memcpy`, `__aeabi_memset`, `__aeabi_memmove`, and `__aeabi_memclr` helpers (and the 4-byte and 8-byte forms). Headers under `board/include` stand in for the freestanding C headers, so the build does not depend on the compiler resource directory.

```
make
make run
make test
make size
make size-step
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

`make test` on QEMU checks boot, the UART line `ready`, the HTTP responses above, a split request, pipelined requests, a header at the limit, an oversized header, a request that fills the receive buffer, keep-alive, four simultaneous connections and a fifth that is aborted (reset), the LAN9118 word-count plan, and the size report. The size report fails the build when flash exceeds 128 KiB, static RAM exceeds 64 KiB, the painted stack high-water exceeds the 8 KiB reservation, or `malloc`, `free`, `calloc`, `realloc`, or `sbrk` appear in the image. The unused reserved stack is the margin. Compiled C flash and the painted stack can vary with the compiler, so `make test` does not fail when the README size table disagrees with a local image. It prints a warning instead. The assembled `core/*.s` is compared exactly by the emit job.

Trusted on this image: the Muro asm emitter, lwIP 2.2.1, the LAN9118 driver against QEMU's model, and the CMSDK UART. The books are checked in the Muro toolchain. This tree runs the emitted assembly.

## Size

From the CI image, built with clang-18 on Ubuntu 24.04. Totals come from `arm-none-eabi-size`. Component rows are linked input sections. Alignment fill and an 8 byte unwind index make up the gap between the component sum and the total. A local `make size` may differ in the compiled C rows and in the painted stack; the assembled core and the RAM totals should match.

| | bytes | KiB | budget |
| --- | ---: | ---: | --- |
| flash | 79992 | 78.1 | target 96 KiB, hard 128 KiB |
| RAM | 45600 | 44.5 | target 48 KiB, hard 64 KiB |
| stack high-water | 3156 | 3.1 | target 4 KiB, hard 8 KiB |
| heap | 0 | 0 | hard 0 |

| component | flash bytes | RAM bytes |
| --- | ---: | ---: |
| core (`conn.s`) | 43096 | 0 |
| glue | 2242 | 33592 |
| lwIP | 32999 | 10449 |
| board | 6883 | 1524 |

The linked connection step is 42.1 KiB. The aim for the emitted core was under 32 KiB. On clang-18, flash is 78.1 KiB, inside the 96 KiB target and the 128 KiB hard cap. With `step.s` linked as well (`make size-step`), flash is 108200 bytes (105.7 KiB), inside the hard cap and over the target. `scripts/size-report.sh --markdown` prints these tables from the current image. `scripts/size-report.sh --check-readme README.md` reports drift as a warning. CI, on the pinned clang-18 toolchain, runs the same check with `--strict` and fails when the tables drift.

## Stack

The linker reserves 8 KiB (`_stack_limit = _stack_top - 8K`). The aim was 4 KiB. After `make test` on the CI clang-18 image the painted high-water is about 3156 bytes, which is inside that aim. The mark includes a SysTick exception frame that lands at whatever depth the main loop has when the tick fires, so it moves by a few words between runs of the same image (3156 and 3176 on CI). The README check accepts a stack row within 64 bytes of the image. Startup fills the reserved range with `0xA5A5A5A5`. The high-water is the distance from the top down to the first word that still holds the pattern.

`clang -fstack-usage` on the C files tops out at 96 bytes (`tcp_write`). The receive path nests these book frames. The size is the pushed registers plus every prologue `sub sp`:

| function | frame bytes |
| --- | ---: |
| `step` | 344 |
| `stepAt` | 304 |
| `onRead` | 264 |
| `onBytes` | 88 |
| `classify` | 160 |
| `classifySt` | 128 |
| `statusOfSt` | 144 |

Those seven frames are 1432 bytes, and `muro_call_step` adds 168 bytes to copy the connection and the event onto the stack. The largest prologue in `conn.s` is `sawHalfDone` at 912 bytes. That function calls `step` from a book witness. It is not the server entry.

The reservation stays 8 KiB. The measured mark leaves 940 bytes under 4 KiB, but it is the deepest chain that `make test` drives, not a bound on every chain, so shrinking the reservation is a separate change that needs a worst-case bound first.

## Layout

- `core/`: assembly emitted from the muro-http books
- `glue/`: fixed connection table, byte movement, constant responses chosen by the book
- `board/`: vector table, linker script (128 KiB flash, 64 KiB RAM), UART, SysTick, LAN9118, aeabi helpers
- `third_party/lwip`: lwIP `STABLE-2_2_1_RELEASE` (`src/` and `COPYING`), `NO_SYS=1`, raw API, static pools
- `scripts/`: emit, QEMU, HTTP checks, size report

GitHub Actions on Ubuntu 24.04 installs `clang-18`, `binutils-arm-none-eabi`, `qemu-system-arm`, `curl`, and `python3`, builds with `CLANG=clang-18`, runs `make test` (host port 8080), checks that `step.s` fits in flash with `make size-step`, writes `make size`, the markdown tables, and the `make size-step` sizes to the job summary, and checks that the README size tables match the image. A second job checks out Muro `c09c240b41448289c21655e1573032f584310357` (v0.27.4) and muro-http `6727eec85056d1860becc31d29cd798ec0a04797`, re-emits `core/*.s`, and requires an empty diff.

## License

MIT. See [LICENSE](LICENSE). lwIP keeps its own `COPYING`.
