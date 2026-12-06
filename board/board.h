#ifndef BOARD_H
#define BOARD_H

#include <stdint.h>

struct netif;

void uart_init(void);
void uart_puts(const char *text);
void uart_putc(char c);
void uart_u32(uint32_t n);

void systick_init(void);
uint32_t stack_used(void);

void lan9118_poll(struct netif *netif);
int lan9118_bringup(struct netif *netif);

#endif
