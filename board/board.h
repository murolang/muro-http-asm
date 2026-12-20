#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

struct netif;

/* Bring up board clocks, UART console, and 1 ms SysTick timer. */
void board_init(void);

void uart_init(void);
void uart_puts(const char *text);
void uart_putc(char c);
void uart_u32(uint32_t n);

void systick_init(void);
uint32_t stack_used(void);

/* Initialize the board's Ethernet controller and register lwIP netif. */
int board_net_bringup(struct netif *netif);
/* Poll RX frames, link state, and (when enabled) DHCP status logging. */
void board_net_poll(struct netif *netif);

#endif
