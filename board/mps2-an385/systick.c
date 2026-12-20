#include "board.h"

#include <stdint.h>

/* MPS2 AN385 SYSCLK is 25 MHz. One millisecond per interrupt. */

#define SYST_CSR (*(volatile uint32_t *)0xE000E010u)
#define SYST_RVR (*(volatile uint32_t *)0xE000E014u)
#define SYST_CVR (*(volatile uint32_t *)0xE000E018u)

static volatile uint32_t ticks;

void SysTick_Handler(void) { ticks++; }

void systick_init(void) {
  SYST_RVR = 25000u - 1u;
  SYST_CVR = 0u;
  SYST_CSR = 7u;
}

void board_init(void) {
  uart_init();
  systick_init();
}

uint32_t sys_now(void) { return ticks; }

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
