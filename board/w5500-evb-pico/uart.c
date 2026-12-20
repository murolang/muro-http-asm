#include "board.h"
#include "rp2040.h"

#include <stdint.h>

/* RP2040 PL011 UART0 on GP0 (TX) / GP1 (RX), 115200 8N1 from 125 MHz clk_peri:
   125,000,000 / (16 * 115200) = 67.81684 -> IBRD = 67, FBRD = 52. */

void uart_init(void) {
  rp2040_reset_unreset(RESET_UART0);

  /* Configure GP0 (TX) and GP1 (RX) for UART0. */
  PAD_GPIO(PIN_UART0_TX) = PAD_DRIVE_4MA | PAD_SCHMITT | PAD_IE;
  PAD_GPIO(PIN_UART0_RX) = PAD_DRIVE_4MA | PAD_SCHMITT | PAD_IE | PAD_PUE;
  IO_GPIO_CTRL(PIN_UART0_TX) = FUNCSEL_UART;
  IO_GPIO_CTRL(PIN_UART0_RX) = FUNCSEL_UART;

  UART0_CR = 0u;
  UART0_IBRD = 67u;
  UART0_FBRD = 52u;
  UART0_LCR_H = (3u << 5) | (1u << 4); /* 8-bit word length + FIFO enable */
  UART0_CR = (1u << 9) | (1u << 8) | (1u << 0); /* RXE | TXE | UARTEN */
}

void uart_putc(char c) {
  while ((UART0_FR & UART_FR_TXFF) != 0u) {
  }
  UART0_DR = (uint8_t)c;
}

void uart_puts(const char *text) {
  while (*text != 0) {
    if (*text == '\n') {
      uart_putc('\r');
    }
    uart_putc(*text);
    text++;
  }
}

void uart_u32(uint32_t n) {
  char buf[10];
  int i = 0;
  if (n == 0u) {
    uart_putc('0');
    return;
  }
  while (n != 0u && i < 10) {
    buf[i] = (char)('0' + (n % 10u));
    n /= 10u;
    i++;
  }
  while (i > 0) {
    i--;
    uart_putc(buf[i]);
  }
}
