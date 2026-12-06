# muro-http-asm

A verified HTTP/1.1 and WebSocket server for Cortex-M microcontrollers, with no heap.

The protocol logic (request parsing, the HTTP/1.1 connection step, WebSocket handshake and framing) is not hand-written. It is emitted as Cortex-M Thumb assembly by Muro's `--backend asm` from the same checked protocol books that drive [muro-http](https://github.com/murolang/muro-http) (C) and [muro-http-rs](https://github.com/murolang/muro-http-rs) (Rust). A small C layer moves bytes between that core and a TCP/IP stack and network driver. Every buffer is sized at build time.

This is a microcontroller showcase, not a throughput race: C and Rust remain the high-throughput backends. The point is verified protocol handling running on a tiny chip.

## Status

Early. The first target is an emulated Arm MPS2 board (Cortex-M3, LAN9118 Ethernet) under QEMU, reached from the host through user-mode networking. Real hardware comes later. See the design issue for architecture, milestones and memory budgets.

## Layout (planned)

- `core/`: assembly emitted from the muro-http books, never edited by hand
- `glue/`: C between the emitted core and the network stack
- `board/`: startup, linker script, UART and LAN9118 driver
- `third_party/`: the TCP/IP stack
- `scripts/`: emit, build, and QEMU run scripts

## License

MIT. See [LICENSE](LICENSE).
