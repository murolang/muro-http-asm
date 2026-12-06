#ifndef BOARD_CC_H
#define BOARD_CC_H

#define BYTE_ORDER LITTLE_ENDIAN

#define LWIP_NO_INTTYPES_H 1
#define LWIP_NO_CTYPE_H 1
#define LWIP_NO_UNISTD_H 1

#define X8_F "02x"
#define U16_F "u"
#define S16_F "d"
#define X16_F "x"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#define SZT_F "u"

#define LWIP_PLATFORM_DIAG(x) do { } while (0)
#define LWIP_PLATFORM_ASSERT(message) \
  do { \
    uart_puts("assert "); \
    uart_puts(message); \
    uart_puts("\n"); \
    for (;;) { } \
  } while (0)

void uart_puts(const char *text);

#endif
