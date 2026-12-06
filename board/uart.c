#include <stdint.h>

/* CMSDK APB UART0 on MPS2. QEMU prints this on -serial. */

#define UART_BASE 0x40004000u
#define UART_DATA (*(volatile uint32_t *)(UART_BASE + 0x00u))
#define UART_STATE (*(volatile uint32_t *)(UART_BASE + 0x04u))
#define UART_CTRL (*(volatile uint32_t *)(UART_BASE + 0x08u))
#define UART_BAUD (*(volatile uint32_t *)(UART_BASE + 0x10u))

#define UART_TX_FULL 1u
#define UART_TX_EN 1u

void uart_init(void) {
  UART_BAUD = 16u;
  UART_CTRL = UART_TX_EN;
}

void uart_putc(char c) {
  while ((UART_STATE & UART_TX_FULL) != 0u) {
  }
  UART_DATA = (uint8_t)c;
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
