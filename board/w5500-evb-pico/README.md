# W5500-EVB-Pico hardware target (M4)

Bare-metal RP2040 (Cortex-M0+) + WIZnet W5500 Ethernet (SPI0 in MACRAW mode) target running the exact same emitted Cortex-M0 protocol core (`core/*.s`), HTTP/WebSocket C glue (`glue/`), and static-pool lwIP 2.2.1 stack as the QEMU `mps2-an385` image, with zero Pico SDK and zero heap.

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
| GP21 | SIO input (pull-up) | W5500 INTn |
| GP25 | SIO output | Onboard LED (lit once link + IPv4 are up) |

External flash is the onboard 2 MiB Winbond W25Q16JV. `boot2.s` configures RP2040 `XIP_SSI` for universal SPI `03h` XIP reads (`BAUDR=4`, 31.25 MHz at 125 MHz `clk_sys`), padded to 256 bytes with the RP2040 BootROM MPEG-2 CRC-32 (`scripts/pad-boot2.py`).

## Building the `.uf2`

Default build uses **DHCP** (and enables ICMP ping) with MAC `02:4d:55:52:4f:01`:

```sh
make pico
make size-pico
```

This writes `build/w5500-evb-pico/http.elf` and `build/w5500-evb-pico/http.uf2`.

To build with a **static IPv4** override (disables DHCP/UDP) and/or a custom **MAC address**:

```sh
make pico STATIC_IP=1 IP=192.168.1.50 MASK=255.255.255.0 GW=192.168.1.1
make pico MAC=02:4d:55:52:4f:02
```

Run host-side verification of the W5500 MACRAW framing logic, Cortex-M0+ division helpers (`aeabi_div.s` in `fuzz/thumb_vm.c`), boot2 CRC-32, ARMv6-M ELF attributes, UF2 block layout, and memory caps:

```sh
make test-pico
```

## Flashing and running

1. Hold **BOOTSEL** on the W5500-EVB-Pico while plugging in USB (or pressing **RUN**). A mass-storage drive named `RPI-RP2` mounts.
2. Copy `build/w5500-evb-pico/http.uf2` onto `RPI-RP2`. The board reboots automatically.
3. Connect Ethernet and (optionally) a 3.3 V USB-UART adapter to GP0 (TX) and GND at **115200 8N1**:

```text
board w5500-evb-pico mac 02:4d:55:52:4f:01
link up
dhcp started
ready
ip 192.168.1.42 mask 255.255.255.0 gw 192.168.1.1
stack 3624
```

4. Test from another host on the LAN:

```sh
ping -c 3 192.168.1.42
curl -i http://192.168.1.42/
```

WebSocket echo is served on `ws://<board-ip>/ws`.

## Budget

Even with DHCP, UDP, ICMP, RP2040 `boot2`, PLL/UART/SPI drivers, and the W5500 MACRAW driver, the image stays inside the same **128 KiB flash / 64 KiB static RAM / 8 KiB stack / 0 heap** hard caps enforced by `scripts/size-report.sh` (the linker script caps RAM at 64 KiB out of RP2040's 264 KiB SRAM).
