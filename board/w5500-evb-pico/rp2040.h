#ifndef BOARD_W5500_EVB_PICO_RP2040_H
#define BOARD_W5500_EVB_PICO_RP2040_H

#include <stddef.h>
#include <stdint.h>

/* Minimal RP2040 register definitions for W5500-EVB-Pico.
   All addresses and bit positions match the RP2040 Datasheet (Rev 2.1). */

#define REG32(addr) (*(volatile uint32_t *)(addr))

/* Atomic register alias offsets (RP2040 datasheet section 2.1.2). */
#define ATOMIC_SET_OFF 0x2000u
#define ATOMIC_CLR_OFF 0x3000u

/* Subsystem Reset Controller (RESETS) */
#define RESETS_BASE      0x4000C000u
#define RESETS_RESET     REG32(RESETS_BASE + 0x00u)
#define RESETS_RESET_SET REG32(RESETS_BASE + ATOMIC_SET_OFF + 0x00u)
#define RESETS_RESET_CLR REG32(RESETS_BASE + ATOMIC_CLR_OFF + 0x00u)
#define RESETS_DONE      REG32(RESETS_BASE + 0x08u)

#define RESET_IO_BANK0   (1u << 5)
#define RESET_PADS_BANK0 (1u << 8)
#define RESET_PLL_SYS    (1u << 12)
#define RESET_SPI0       (1u << 16)
#define RESET_UART0      (1u << 22)

/* Clocks */
#define CLOCKS_BASE       0x40008000u
#define CLK_REF_CTRL      REG32(CLOCKS_BASE + 0x30u)
#define CLK_REF_SELECTED  REG32(CLOCKS_BASE + 0x38u)
#define CLK_SYS_CTRL      REG32(CLOCKS_BASE + 0x3Cu)
#define CLK_SYS_DIV       REG32(CLOCKS_BASE + 0x40u)
#define CLK_SYS_SELECTED  REG32(CLOCKS_BASE + 0x44u)
#define CLK_PERI_CTRL     REG32(CLOCKS_BASE + 0x48u)
#define CLK_SYS_RESUS     REG32(CLOCKS_BASE + 0x78u)

/* Crystal Oscillator (12 MHz on W5500-EVB-Pico) */
#define XOSC_BASE         0x40024000u
#define XOSC_CTRL         REG32(XOSC_BASE + 0x00u)
#define XOSC_STATUS       REG32(XOSC_BASE + 0x04u)
#define XOSC_STARTUP      REG32(XOSC_BASE + 0x0Cu)

#define XOSC_ENABLE_1_15MHZ ((0xFABu << 12) | 0xAA0u)
#define XOSC_STATUS_STABLE  (1u << 31)

/* System PLL (PLL_SYS) */
#define PLL_SYS_BASE      0x40028000u
#define PLL_SYS_CS        REG32(PLL_SYS_BASE + 0x00u)
#define PLL_SYS_PWR       REG32(PLL_SYS_BASE + 0x04u)
#define PLL_SYS_FBDIV_INT REG32(PLL_SYS_BASE + 0x08u)
#define PLL_SYS_PRIM      REG32(PLL_SYS_BASE + 0x0Cu)

#define PLL_CS_LOCK       (1u << 31)
#define PLL_PWR_PD        (1u << 0)
#define PLL_PWR_POSTDIVPD (1u << 3)
#define PLL_PWR_VCOPD     (1u << 5)

/* Watchdog tick generator (1 MHz tick from 12 MHz XOSC) */
#define WATCHDOG_TICK     REG32(0x4005802Cu)

/* Ring Oscillator (for non-crypto DHCP XID seeding) */
#define ROSC_RANDOMBIT    REG32(0x4006001Cu)

/* IO Bank 0 & Pads Bank 0 */
#define IO_BANK0_BASE     0x40014000u
#define IO_GPIO_CTRL(pin) REG32(IO_BANK0_BASE + 0x04u + ((uint32_t)(pin) * 8u))

#define PADS_BANK0_BASE   0x4001C000u
#define PAD_GPIO(pin)     REG32(PADS_BANK0_BASE + 0x04u + ((uint32_t)(pin) * 4u))

#define FUNCSEL_SPI       1u
#define FUNCSEL_UART      2u
#define FUNCSEL_SIO       5u

#define PAD_SLEWFAST      (1u << 0)
#define PAD_SCHMITT       (1u << 1)
#define PAD_PDE           (1u << 2)
#define PAD_PUE           (1u << 3)
#define PAD_DRIVE_4MA     (1u << 4)
#define PAD_IE            (1u << 6)
#define PAD_OD            (1u << 7)

/* Single-Cycle IO (SIO) */
#define SIO_BASE          0xD0000000u
#define SIO_GPIO_IN       REG32(SIO_BASE + 0x04u)
#define SIO_GPIO_OUT      REG32(SIO_BASE + 0x10u)
#define SIO_GPIO_OUT_SET  REG32(SIO_BASE + 0x14u)
#define SIO_GPIO_OUT_CLR  REG32(SIO_BASE + 0x18u)
#define SIO_GPIO_OUT_XOR  REG32(SIO_BASE + 0x1Cu)
#define SIO_GPIO_OE       REG32(SIO_BASE + 0x20u)
#define SIO_GPIO_OE_SET   REG32(SIO_BASE + 0x24u)
#define SIO_GPIO_OE_CLR   REG32(SIO_BASE + 0x28u)

/* PL011 UART0 (GP0 TX / GP1 RX) */
#define UART0_BASE        0x40034000u
#define UART0_DR          REG32(UART0_BASE + 0x00u)
#define UART0_FR          REG32(UART0_BASE + 0x18u)
#define UART0_IBRD        REG32(UART0_BASE + 0x24u)
#define UART0_FBRD        REG32(UART0_BASE + 0x28u)
#define UART0_LCR_H       REG32(UART0_BASE + 0x2Cu)
#define UART0_CR          REG32(UART0_BASE + 0x30u)

#define UART_FR_TXFF      (1u << 5)

/* PL022 SPI0 (W5500-EVB-Pico hardwired pins) */
#define SPI0_BASE         0x4003C000u
#define SPI0_CR0          REG32(SPI0_BASE + 0x00u)
#define SPI0_CR1          REG32(SPI0_BASE + 0x04u)
#define SPI0_DR           REG32(SPI0_BASE + 0x08u)
#define SPI0_SR           REG32(SPI0_BASE + 0x0Cu)
#define SPI0_CPSR         REG32(SPI0_BASE + 0x10u)

#define SPI_SR_TNF        (1u << 1)
#define SPI_SR_RNE        (1u << 2)
#define SPI_SR_BSY        (1u << 4)

/* W5500-EVB-Pico fixed PCB pinout */
#define PIN_UART0_TX      0u
#define PIN_UART0_RX      1u
#define PIN_W5500_MISO    16u
#define PIN_W5500_CS      17u
#define PIN_W5500_SCK     18u
#define PIN_W5500_MOSI    19u
#define PIN_W5500_RST     20u
#define PIN_W5500_INT     21u
#define PIN_LED           25u

/* System clock frequency after rp2040_clock_init() */
#define RP2040_SYS_HZ     125000000u

/* Internal board helpers shared across board/w5500-evb-pico C files. */
void rp2040_reset_unreset(uint32_t mask);
void rp2040_clock_init(void);
void rp2040_delay_ms(uint32_t ms);
void rp2040_led_set(int on);
uint32_t rp2040_rand32(void);

void spi0_init(void);
void spi0_cs_low(void);
void spi0_cs_high(void);
void spi0_rst_low(void);
void spi0_rst_high(void);
void spi0_xfer(const uint8_t *tx, uint8_t *rx, size_t len);

#endif
