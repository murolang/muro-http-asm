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
- `Content-Length` above 16384 returns 413, and the body is not read
- three `GET /` responses share one TCP connection

`make` links `conn.s`. `request.s` and `step.s` are in the tree because they emit and assemble. `step.s` stays out of the link: the reachable text of `stepFact` is 157459 bytes, already past the 128 KiB flash hard limit before lwIP. A header block the connection step calls malformed is answered 400 (origin 1). The 431 and 414 split stays in `step.muro`. The C glue does not reimplement it.

The glue sends no idle ticks. A tick in the read or idle phase shuts the connection, so this image leaves that event unused.

Each connection has a 2048 byte receive buffer (four connections). When a request does not fit, the UART prints `full` and the connection closes. That limit is the fixed buffer. The status line, when the book runs, still comes from the book.

## Build and run

Install `clang`, `binutils-arm-none-eabi`, `qemu-system-arm`, `curl`, and `python3`. There is no `arm-none-eabi-gcc` and no libc. The board layer supplies `memcpy`, `memset`, `memmove`, `memcmp`, `strlen`, `strcmp`, `strncmp`, and `atoi`.

```
make
make run
make test
make size
```

`PORT` defaults to 18080. `make run` starts:

```
qemu-system-arm -M mps2-an385 -nographic -kernel build/http.elf \
  -nic user,mac=52:54:00:12:34:56,hostfwd=tcp:127.0.0.1:18080-:80
```

The serial console prints `ready` when the interface is up. The guest address is 10.0.2.15/24, gateway 10.0.2.2. The guest listens on port 80.

Regenerating `core/*.s` needs a Muro checkout with the unsigned-division and flat-boxed fixes (0.26.9, branch `asm-div-boxed`, not yet a Hex release) and a muro-http checkout:

```
MURO_SRC=../muro MURO_HTTP=../muro-http sh scripts/emit.sh
```

`core/README.md` records the commits these files were emitted from.

## What is verified, and what is trusted

`make test` on QEMU checks boot, the UART line `ready`, the HTTP responses above, keep-alive, and the size report. The size report fails the build when flash exceeds 128 KiB, static RAM exceeds 64 KiB, the painted stack high-water exceeds 8 KiB, or `malloc`, `free`, `calloc`, `realloc`, or `sbrk` appear in the image.

Trusted on this image: the Muro asm emitter, lwIP 2.2.1, the LAN9118 driver against QEMU's model, and the CMSDK UART. The books are checked in the Muro toolchain. This tree runs the emitted assembly.

## Size

From `build/http.elf` after `make test`. Totals come from `arm-none-eabi-size`. Component rows are linked input sections. Alignment fill and an 8 byte unwind index make up the gap between the component sum and the total.

| | bytes | KiB | budget |
| --- | ---: | ---: | --- |
| flash | 95432 | 93.2 | target 96 KiB, hard 128 KiB |
| RAM | 21008 | 20.5 | target 48 KiB, hard 64 KiB |
| stack high-water | 6192 | 6.0 | target 4 KiB, hard 8 KiB |
| heap | 0 | 0 | hard 0 |

| component | flash bytes | RAM bytes |
| --- | ---: | ---: |
| core (`conn.s`) | 61978 | 0 |
| glue | 1923 | 9000 |
| lwIP | 25056 | 10449 |
| board | 6333 | 1524 |

The linked connection step is 60.5 KiB. The aim for the emitted core was under 32 KiB. Flash still fits the 96 KiB target. The stack aim was 4 KiB. The painted high-water is 6192 bytes, inside the 8 KiB hard limit.

## Layout

- `core/`: assembly emitted from the muro-http books
- `glue/`: fixed connection table, byte movement, constant responses chosen by the book
- `board/`: vector table, linker script (128 KiB flash, 64 KiB RAM), UART, SysTick, LAN9118
- `third_party/lwip`: lwIP `STABLE-2_2_1_RELEASE` (`src/` and `COPYING`), `NO_SYS=1`, raw API, static pools
- `scripts/`: emit, QEMU, HTTP checks, size report

GitHub Actions on `ubuntu-latest` installs the same packages, runs `make` and `make test` (host port 8080), and the size report is part of that test. Re-emitting `core/*.s` in CI waits until the Muro fixes are released. The image job builds the committed assembly.

## License

MIT. See [LICENSE](LICENSE). lwIP keeps its own `COPYING`.
