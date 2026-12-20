#include "rp2040.h"

#include <stddef.h>
#include <stdint.h>

/* RP2040 PL022 SPI0 for W5500-EVB-Pico:
     GP16 = MISO (SPI0 RX)
     GP17 = CSn  (software SIO output, active low)
     GP18 = SCK  (SPI0 SCK)
     GP19 = MOSI (SPI0 TX)
     GP20 = RSTn (software SIO output, active low)
     GP21 = INTn (software SIO input, active low, pull-up)
   Clock: clk_peri (125 MHz) / (CPSR=8 * (1 + SCR=0)) = 15.625 MHz, SPI Mode 0. */

void spi0_init(void) {
  rp2040_reset_unreset(RESET_SPI0);

  /* Software-controlled CSn (idle high) and RSTn (idle high).
     GP21 is hardwired to W5500 INTn on the PCB; keep it as a pulled-up input
     so the line stays defined while the driver polls and clears Sn_IR. */
  PAD_GPIO(PIN_W5500_CS) = PAD_DRIVE_4MA | PAD_SLEWFAST | PAD_IE;
  PAD_GPIO(PIN_W5500_RST) = PAD_DRIVE_4MA | PAD_IE;
  PAD_GPIO(PIN_W5500_INT) = PAD_SCHMITT | PAD_IE | PAD_PUE;
  SIO_GPIO_OUT_SET = (1u << PIN_W5500_CS) | (1u << PIN_W5500_RST);
  SIO_GPIO_OE_SET = (1u << PIN_W5500_CS) | (1u << PIN_W5500_RST);
  SIO_GPIO_OE_CLR = (1u << PIN_W5500_INT);
  IO_GPIO_CTRL(PIN_W5500_CS) = FUNCSEL_SIO;
  IO_GPIO_CTRL(PIN_W5500_RST) = FUNCSEL_SIO;
  IO_GPIO_CTRL(PIN_W5500_INT) = FUNCSEL_SIO;

  /* Hardware SPI0 pins (MISO, SCK, MOSI). */
  PAD_GPIO(PIN_W5500_MISO) = PAD_SCHMITT | PAD_IE;
  PAD_GPIO(PIN_W5500_SCK) = PAD_DRIVE_4MA | PAD_SLEWFAST | PAD_IE;
  PAD_GPIO(PIN_W5500_MOSI) = PAD_DRIVE_4MA | PAD_SLEWFAST | PAD_IE;
  IO_GPIO_CTRL(PIN_W5500_MISO) = FUNCSEL_SPI;
  IO_GPIO_CTRL(PIN_W5500_SCK) = FUNCSEL_SPI;
  IO_GPIO_CTRL(PIN_W5500_MOSI) = FUNCSEL_SPI;

  /* PL022 Master mode, 8-bit, CPOL=0 CPHA=0 (Mode 0), 15.625 MHz. */
  SPI0_CR1 = 0u;
  SPI0_CPSR = 8u;
  SPI0_CR0 = 7u; /* DSS = 7 (8-bit), FRF = 0 (SPI), SPO = 0, SPH = 0, SCR = 0 */
  SPI0_CR1 = 2u; /* SSE = 1, MS = 0 (master) */
}

void spi0_cs_low(void) { SIO_GPIO_OUT_CLR = (1u << PIN_W5500_CS); }

void spi0_cs_high(void) { SIO_GPIO_OUT_SET = (1u << PIN_W5500_CS); }

void spi0_rst_low(void) { SIO_GPIO_OUT_CLR = (1u << PIN_W5500_RST); }

void spi0_rst_high(void) { SIO_GPIO_OUT_SET = (1u << PIN_W5500_RST); }

void spi0_xfer(const uint8_t *tx, uint8_t *rx, size_t len) {
  size_t tx_i = 0u;
  size_t rx_i = 0u;
  while (rx_i < len) {
    /* Keep at most 4 bytes in flight so the 8-entry RX FIFO never overflows. */
    while (tx_i < len && (tx_i - rx_i) < 4u && (SPI0_SR & SPI_SR_TNF) != 0u) {
      SPI0_DR = tx ? (uint32_t)tx[tx_i] : 0u;
      tx_i++;
    }
    while (rx_i < len && (SPI0_SR & SPI_SR_RNE) != 0u) {
      uint8_t b = (uint8_t)SPI0_DR;
      if (rx) {
        rx[rx_i] = b;
      }
      rx_i++;
    }
  }
  while ((SPI0_SR & SPI_SR_BSY) != 0u) {
  }
}
