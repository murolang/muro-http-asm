#include "board.h"
#include "rp2040.h"

#include <stdint.h>

/* RP2040 clk_sys is 125 MHz. One millisecond per SysTick interrupt. */

#define SYST_CSR (*(volatile uint32_t *)0xE000E010u)
#define SYST_RVR (*(volatile uint32_t *)0xE000E014u)
#define SYST_CVR (*(volatile uint32_t *)0xE000E018u)

static volatile uint32_t ticks;

void SysTick_Handler(void) { ticks++; }

void systick_init(void) {
  SYST_RVR = (RP2040_SYS_HZ / 1000u) - 1u;
  SYST_CVR = 0u;
  SYST_CSR = 7u;
}

uint32_t sys_now(void) { return ticks; }

void rp2040_delay_ms(uint32_t ms) {
  uint32_t start = ticks;
  while ((uint32_t)(ticks - start) < ms) {
  }
}

void rp2040_led_set(int on) {
  if (on) {
    SIO_GPIO_OUT_SET = (1u << PIN_LED);
  } else {
    SIO_GPIO_OUT_CLR = (1u << PIN_LED);
  }
}

uint32_t rp2040_rand32(void) {
  uint32_t v = ticks ^ 0x9E3779B9u;
  uint32_t i;
  for (i = 0u; i < 32u; i++) {
    v = (v << 1) | (ROSC_RANDOMBIT & 1u);
    /* Mix so adjacent correlated ROSC samples still spread across bits. */
    v ^= (v >> 13);
  }
  return v;
}

void board_init(void) {
  rp2040_clock_init();

  /* Configure onboard status LED on GP25 (off until link/IP ready). */
  PAD_GPIO(PIN_LED) = PAD_DRIVE_4MA | PAD_SCHMITT | PAD_IE;
  IO_GPIO_CTRL(PIN_LED) = FUNCSEL_SIO;
  SIO_GPIO_OUT_CLR = (1u << PIN_LED);
  SIO_GPIO_OE_SET = (1u << PIN_LED);

  uart_init();
  systick_init();
}

extern uint32_t _stack_limit;
extern uint32_t _stack_top;

uint32_t stack_used(void) {
  const uint32_t *p = &_stack_limit;
  const uint32_t *top = &_stack_top;
  while (p < top && *p == 0xA5A5A5A5u) {
    p++;
  }
  return (uint32_t)((const uint8_t *)top - (const uint8_t *)p);
}

void HardFault_Handler(void) {
  uart_puts("fault\n");
  for (;;) {
  }
}

void NMI_Handler(void) { HardFault_Handler(); }

void Default_Handler(void) { HardFault_Handler(); }
