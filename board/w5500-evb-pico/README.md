# W5500-EVB-Pico hardware target (M4)

Bare-metal RP2040 (Cortex-M0+) + WIZnet W5500 Ethernet (SPI0 in MACRAW mode) target running the exact same emitted Cortex-M0 protocol core (`core/*.s`), HTTP/WebSocket C glue (`glue/`), and static-pool lwIP 2.2.1 stack as the QEMU `mps2-an385` image, with zero Pico SDK and zero heap.

## Status

**Built and host-verified only — not yet tested on physical hardware.**

CI builds both DHCP and static-IP `.uf2` images with `clang-18`, checks the flash/RAM/heap caps, verifies `boot2` MPEG-2 CRC-32 and UF2/ELF layout (`scripts/test-rp2040-image.py`), runs `aeabi_div.s` inside the ARMv6-M interpreter (`scripts/test-aeabi-div.c`), and exercises the real `w5500_core.c` driver (including the bounded RX/OOM-drop loop `w5500_core_rx_poll()`) against a byte-level W5500 SPI slave emulator (`scripts/test-w5500.c`). The SPI emulator is written from the same reading of the W5500 datasheet as the driver, so it checks driver logic rather than independent silicon; flashing on a physical W5500-EVB-Pico, UART0 bringup, LAN ping/HTTP/WebSocket tests, and hardware stack-watermark measurement have not been run yet.

## Hardware pinout (W5500-EVB-Pico)

| RP2040 GPIO | Function | Connection |
| --- | --- | --- |
| GP0 | UART0 TX | Serial console TX (115200 8N1, 3.3 V) |
| GP1 | UART0 RX | Serial console RX |
| GP16 | SPI0 RX (MISO) | W5500 MISO (hardwired) |
| GP17 | SIO output | W5500 CSn (software-controlled, active low) |
| GP18 | SPI0 SCK | W5500 SCLK (15.625 MHz, SPI Mode 0) |
| GP19 | SPI0 TX (MOSI) | W5500 MOSI |
| GP20 | SIO output | W5500 RSTn (active low) |
| GP21 | SIO input (pull-up) | W5500 INTn (kept pulled up while driver polls and clears `Sn_IR`) |
| GP25 | SIO output | Onboard LED (lit once link + IPv4 are up) |

External flash is the onboard 2 MiB Winbond W25Q16JV. `boot2.s` configures RP2040 `XIP_SSI` for universal SPI `03h` XIP reads (`BAUDR=4`, 31.25 MHz at 125 MHz `clk_sys`), padded to 256 bytes with the RP2040 BootROM MPEG-2 CRC-32 (`scripts/pad-boot2.py`).

## Building the `.uf2`

Default build uses **DHCP** (and enables ICMP ping) with locally administered MAC `02:4d:55:52:4f:01`:

```sh
make pico
make size-pico
```

This writes `build/w5500-evb-pico/http.elf` and `build/w5500-evb-pico/http.uf2`.

> **MAC address warning:** Every default build shares the same MAC (`02:4d:55:52:4f:01`). Two boards on the same LAN will conflict unless each image is built with a distinct `MAC=02:xx:xx:xx:xx:xx` override.

To build with a **static IPv4** override (disables DHCP/UDP) and/or a custom **MAC address** (malformed values fail immediately at Make parse time):

```sh
make pico STATIC_IP=1 IP=192.168.1.50 MASK=255.255.255.0 GW=192.168.1.1
make pico MAC=02:4d:55:52:4f:02
```

Run host-side verification of the W5500 SPI driver (`w5500_core.c`), Cortex-M0+ division helpers (`aeabi_div.s` in `fuzz/thumb_vm.c`), boot2 CRC-32, ARMv6-M ELF attributes, UF2 block layout, and flash/RAM/heap caps:

```sh
make test-pico
```

## Flashing and expected UART0 output

1. Hold **BOOTSEL** on the W5500-EVB-Pico while plugging in USB (or pressing **RUN**). A mass-storage drive named `RPI-RP2` mounts.
2. Copy `build/w5500-evb-pico/http.uf2` onto `RPI-RP2`. The board reboots automatically.
3. Connect Ethernet and (optionally) a 3.3 V USB-UART adapter to GP0 (TX) and GND at **115200 8N1**. Expected boot messages:
   - `board w5500-evb-pico mac <mac>`
   - `link down` right after W5500 reset while PHY link negotiation runs (typically 1–3 s)
   - `dhcp started` (or `ip <addr> mask <mask> gw <gw>` in `STATIC_IP=1` builds)
   - `ready` once the HTTP/WebSocket TCP listener on port 80 is bound
   - `link up` once Ethernet negotiates, followed by `ip <addr> mask <mask> gw <gw>` when DHCP acquires a lease
   - `stack <bytes>` whenever the runtime painted stack high-water mark increases
   - On W5500 SPI init failure (retried 3 times with a hardware reset pulse), `w5500 init fail try <n> rc -<code> ver 0x<ver>` followed by `lan`
4. Once an IP is printed, test from another host on the LAN:

```sh
ping -c 3 <board-ip>
curl -i http://<board-ip>/
```

WebSocket echo is served on `ws://<board-ip>/ws`.

## Budget

- **Flash (128 KiB hard cap), static RAM (64 KiB hard cap), and heap (0):** enforced in CI by `make size-pico` (`scripts/size-report.sh`). The linker script caps RAM at 64 KiB out of RP2040's 264 KiB SRAM.
- **Stack (8 KiB reservation):** reserved at link time (`link.ld` places `_stack_limit` 8 KiB below the top of the 64 KiB RAM region and checks `_ebss <= _stack_limit`, though without an MPU guard a runtime overflow would silently corrupt `.bss`) and painted at runtime (`0xA5A5A5A5`, logged as `stack <bytes>` on UART0). CI does **not** run the RP2040 binary on hardware, so `make size-pico` prints `stack not measured`.
