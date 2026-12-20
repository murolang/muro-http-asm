#include "lwip/opt.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/etharp.h"
#include "lwip/stats.h"
#include "lwip/sys.h"
#include "netif/ethernet.h"
#if LWIP_DHCP
#include "lwip/dhcp.h"
#endif

#include "board.h"
#include "rp2040.h"
#include "w5500_frame.h"

#include <stddef.h>
#include <stdint.h>

/* WIZnet W5500 Ethernet controller driver in MACRAW mode (Socket 0) over
   RP2040 SPI0 for W5500-EVB-Pico. Zero heap; all buffers are static.

   MAC address defaults to locally administered 02:4d:55:52:4f:01 ("MURO"+01)
   and can be overridden at build time with MAC=xx:xx:xx:xx:xx:xx.
   IPv4 defaults to DHCP (printing `ip A.B.C.D ...` on UART0 once bound) and
   can be overridden at build time with STATIC_IP=1 IP=... MASK=... GW=... */

#ifndef BOARD_MAC_0
#define BOARD_MAC_0 0x02u
#define BOARD_MAC_1 0x4Du
#define BOARD_MAC_2 0x55u
#define BOARD_MAC_3 0x52u
#define BOARD_MAC_4 0x4Fu
#define BOARD_MAC_5 0x01u
#endif

#ifndef BOARD_IP_0
#define BOARD_IP_0 192u
#define BOARD_IP_1 168u
#define BOARD_IP_2 1u
#define BOARD_IP_3 50u
#endif

#ifndef BOARD_MASK_0
#define BOARD_MASK_0 255u
#define BOARD_MASK_1 255u
#define BOARD_MASK_2 255u
#define BOARD_MASK_3 0u
#endif

#ifndef BOARD_GW_0
#define BOARD_GW_0 192u
#define BOARD_GW_1 168u
#define BOARD_GW_2 1u
#define BOARD_GW_3 1u
#endif

#define W5500_CMD_WAIT_N 20000u
#define W5500_TX_WAIT_N  20000u
#define W5500_LINK_POLL_MS 250u

static const uint8_t board_mac[6] = {
  (uint8_t)BOARD_MAC_0, (uint8_t)BOARD_MAC_1, (uint8_t)BOARD_MAC_2,
  (uint8_t)BOARD_MAC_3, (uint8_t)BOARD_MAC_4, (uint8_t)BOARD_MAC_5
};

static uint8_t rx_frame[1520];
#if LWIP_DHCP
static struct dhcp w5500_dhcp;
static uint32_t last_ip_logged;
#endif
static uint32_t last_link_ms;
static int last_link_up = -1;

static void w5500_write_buf(uint16_t addr, uint8_t bsb, const uint8_t *buf, size_t len) {
  uint8_t hdr[3];
  w5500_spi_hdr(addr, bsb, 1, hdr);
  spi0_cs_low();
  spi0_xfer(hdr, NULL, sizeof hdr);
  if (len > 0u) {
    spi0_xfer(buf, NULL, len);
  }
  spi0_cs_high();
}

static void w5500_read_buf(uint16_t addr, uint8_t bsb, uint8_t *buf, size_t len) {
  uint8_t hdr[3];
  w5500_spi_hdr(addr, bsb, 0, hdr);
  spi0_cs_low();
  spi0_xfer(hdr, NULL, sizeof hdr);
  if (len > 0u) {
    spi0_xfer(NULL, buf, len);
  }
  spi0_cs_high();
}

static uint8_t w5500_rd8(uint16_t addr, uint8_t bsb) {
  uint8_t v = 0u;
  w5500_read_buf(addr, bsb, &v, 1u);
  return v;
}

static void w5500_wr8(uint16_t addr, uint8_t bsb, uint8_t v) {
  w5500_write_buf(addr, bsb, &v, 1u);
}

static uint16_t w5500_rd16(uint16_t addr, uint8_t bsb) {
  uint8_t b[2];
  w5500_read_buf(addr, bsb, b, 2u);
  return w5500_be16(b);
}

/* W5500 datasheet requires reading 16-bit dynamic size counters (Sn_TX_FSR,
   Sn_RX_RSR) until two consecutive reads match to avoid mid-update tearing. */
static uint16_t w5500_rd16_stable(uint16_t addr, uint8_t bsb) {
  uint16_t a = w5500_rd16(addr, bsb);
  uint32_t i;
  for (i = 0u; i < 8u; i++) {
    uint16_t b = w5500_rd16(addr, bsb);
    if (a == b) {
      return b;
    }
    a = b;
  }
  return a;
}

static void w5500_wr16(uint16_t addr, uint8_t bsb, uint16_t v) {
  uint8_t b[2];
  b[0] = (uint8_t)(v >> 8);
  b[1] = (uint8_t)(v & 0xFFu);
  w5500_write_buf(addr, bsb, b, 2u);
}

static int w5500_cmd(uint8_t cmd) {
  uint32_t i;
  w5500_wr8(W5500_Sn_CR, W5500_BSB_S0_REG, cmd);
  for (i = 0u; i < W5500_CMD_WAIT_N; i++) {
    if (w5500_rd8(W5500_Sn_CR, W5500_BSB_S0_REG) == 0u) {
      return 0;
    }
  }
  return -1;
}

static int w5500_open_macraw(void) {
  /* MAC filter enabled (MFEN) + MACRAW; BCASTB stays 0 for ARP & DHCP. */
  w5500_wr8(W5500_Sn_MR, W5500_BSB_S0_REG, W5500_Sn_MR_MFEN | W5500_Sn_MR_MACRAW);
  if (w5500_cmd(W5500_Sn_CR_OPEN) != 0) {
    return -1;
  }
  if (w5500_rd8(W5500_Sn_SR, W5500_BSB_S0_REG) != W5500_Sn_SR_MACRAW) {
    return -1;
  }
  return 0;
}

static void uart_hex8(uint8_t v) {
  static const char hex[] = "0123456789abcdef";
  uart_putc(hex[(v >> 4) & 0x0Fu]);
  uart_putc(hex[v & 0x0Fu]);
}

static void uart_mac(const uint8_t m[6]) {
  int i;
  for (i = 0; i < 6; i++) {
    if (i > 0) {
      uart_putc(':');
    }
    uart_hex8(m[i]);
  }
}

static void uart_ip4(const ip4_addr_t *addr) {
  uart_u32(ip4_addr1(addr));
  uart_putc('.');
  uart_u32(ip4_addr2(addr));
  uart_putc('.');
  uart_u32(ip4_addr3(addr));
  uart_putc('.');
  uart_u32(ip4_addr4(addr));
}

static void log_ip_config(const struct netif *netif) {
  uart_puts("ip ");
  uart_ip4(netif_ip4_addr(netif));
  uart_puts(" mask ");
  uart_ip4(netif_ip4_netmask(netif));
  uart_puts(" gw ");
  uart_ip4(netif_ip4_gw(netif));
  uart_puts("\n");
}

static err_t low_level_output(struct netif *netif, struct pbuf *p) {
  struct pbuf *q;
  uint32_t len = p->tot_len;
  uint32_t i;
  uint16_t wr;
  (void)netif;

  if (!w5500_tx_len_ok(len)) {
    LINK_STATS_INC(link.err);
    return ERR_ARG;
  }

  for (i = 0u; i < W5500_TX_WAIT_N; i++) {
    uint16_t fsr = w5500_rd16_stable(W5500_Sn_TX_FSR, W5500_BSB_S0_REG);
    if ((uint32_t)fsr >= len) {
      break;
    }
  }
  if (i >= W5500_TX_WAIT_N) {
    LINK_STATS_INC(link.err);
    return ERR_MEM;
  }

  wr = w5500_rd16(W5500_Sn_TX_WR, W5500_BSB_S0_REG);
  for (q = p; q != NULL; q = q->next) {
    if (q->len > 0u) {
      w5500_write_buf(wr, W5500_BSB_S0_TX, (const uint8_t *)q->payload, q->len);
      wr = w5500_ptr_add(wr, q->len);
    }
  }
  w5500_wr16(W5500_Sn_TX_WR, W5500_BSB_S0_REG, wr);
  if (w5500_cmd(W5500_Sn_CR_SEND) != 0) {
    LINK_STATS_INC(link.err);
    return ERR_IF;
  }
  return ERR_OK;
}

/* 1 and *out_n set: frame copied. 0: RX ring empty. -1: dropped/flushed. */
static int w5500_rx_take(uint8_t *frame, uint16_t cap, uint16_t *out_n) {
  uint16_t rsr = w5500_rd16_stable(W5500_Sn_RX_RSR, W5500_BSB_S0_REG);
  uint16_t rd;
  uint8_t hdr[2];
  uint16_t raw_len;
  struct w5500_rx_plan plan;

  if (rsr < 2u) {
    return 0;
  }
  rd = w5500_rd16(W5500_Sn_RX_RD, W5500_BSB_S0_REG);
  w5500_read_buf(rd, W5500_BSB_S0_RX, hdr, 2u);
  raw_len = w5500_be16(hdr);
  plan = w5500_rx_plan(rsr, raw_len, cap);

  if (plan.action == W5500_RX_KEEP) {
    w5500_read_buf(w5500_ptr_add(rd, 2u), W5500_BSB_S0_RX, frame, plan.frame_len);
  }
  if (plan.advance > 0u) {
    w5500_wr16(W5500_Sn_RX_RD, W5500_BSB_S0_REG, w5500_ptr_add(rd, plan.advance));
    (void)w5500_cmd(W5500_Sn_CR_RECV);
  }
  if (plan.action != W5500_RX_KEEP) {
    return -1;
  }
  *out_n = plan.frame_len;
  return 1;
}

static void w5500_poll_link(struct netif *netif) {
  uint32_t now = sys_now();
  int up;
  if (last_link_up >= 0 && (uint32_t)(now - last_link_ms) < W5500_LINK_POLL_MS) {
    return;
  }
  last_link_ms = now;
  up = (w5500_rd8(W5500_REG_PHYCFGR, W5500_BSB_COMMON) & W5500_PHY_LNK) != 0u;
  if (up == last_link_up) {
    return;
  }
  last_link_up = up;
  if (up) {
    netif_set_link_up(netif);
    uart_puts("link up\n");
#ifdef BOARD_STATIC_IP
    rp2040_led_set(1);
#else
    if (netif_ip4_addr(netif)->addr != 0u) {
      rp2040_led_set(1);
    }
#endif
  } else {
    netif_set_link_down(netif);
    rp2040_led_set(0);
    uart_puts("link down\n");
  }
}

void board_net_poll(struct netif *netif) {
  w5500_poll_link(netif);

  for (;;) {
    uint16_t n = 0u;
    struct pbuf *p;
    int rc = w5500_rx_take(rx_frame, (uint16_t)sizeof rx_frame, &n);
    if (rc == 0) {
      break;
    }
    if (rc < 0) {
      continue;
    }
    p = pbuf_alloc(PBUF_RAW, n, PBUF_POOL);
    if (p == NULL) {
      break;
    }
    pbuf_take(p, rx_frame, n);
    if (netif->input(p, netif) != ERR_OK) {
      pbuf_free(p);
    }
  }

#if LWIP_DHCP
  {
    uint32_t cur_ip = netif_ip4_addr(netif)->addr;
    if (cur_ip != 0u && cur_ip != last_ip_logged) {
      last_ip_logged = cur_ip;
      log_ip_config(netif);
      rp2040_led_set(1);
    } else if (cur_ip == 0u && last_ip_logged != 0u) {
      last_ip_logged = 0u;
      rp2040_led_set(0);
      uart_puts("ip lost\n");
    }
  }
#endif
}

static err_t w5500_netif_init(struct netif *netif) {
  uint32_t i;
  uint8_t s;

  netif->name[0] = 'e';
  netif->name[1] = 'n';
  netif->hwaddr_len = 6;
  for (i = 0u; i < 6u; i++) {
    netif->hwaddr[i] = board_mac[i];
  }
  netif->mtu = 1500;
  netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP;
  netif->output = etharp_output;
  netif->linkoutput = low_level_output;

  spi0_init();

  /* Hardware reset pulse on GP20 (RSTn active low >= 500 us, wait >= 1 ms). */
  spi0_rst_low();
  rp2040_delay_ms(2u);
  spi0_rst_high();
  rp2040_delay_ms(50u);

  /* Verify SPI wiring and W5500 silicon version (0x04). */
  if (w5500_rd8(W5500_REG_VERSIONR, W5500_BSB_COMMON) != W5500_VERSION_ID) {
    return ERR_IF;
  }

  /* Software reset and wait for MR.RST to self-clear. */
  w5500_wr8(W5500_REG_MR, W5500_BSB_COMMON, W5500_MR_RST);
  for (i = 0u; i < W5500_CMD_WAIT_N; i++) {
    if ((w5500_rd8(W5500_REG_MR, W5500_BSB_COMMON) & W5500_MR_RST) == 0u) {
      break;
    }
  }
  if (i >= W5500_CMD_WAIT_N) {
    return ERR_IF;
  }

  /* Program MAC address into SHAR for hardware MAC filtering (MFEN). */
  w5500_write_buf(W5500_REG_SHAR, W5500_BSB_COMMON, board_mac, 6u);

  /* Dedicate all 16 KiB RX + 16 KiB TX W5500 SRAM to Socket 0 (MACRAW). */
  w5500_wr8(W5500_Sn_RXBUF_SIZE, W5500_BSB_S0_REG, 16u);
  w5500_wr8(W5500_Sn_TXBUF_SIZE, W5500_BSB_S0_REG, 16u);
  for (s = 1u; s < 8u; s++) {
    uint8_t bsb = W5500_BSB_Sn_REG(s);
    w5500_wr8(W5500_Sn_RXBUF_SIZE, bsb, 0u);
    w5500_wr8(W5500_Sn_TXBUF_SIZE, bsb, 0u);
  }

  if (w5500_open_macraw() != 0) {
    return ERR_IF;
  }
  return ERR_OK;
}

int board_net_bringup(struct netif *netif) {
  ip4_addr_t ip;
  ip4_addr_t mask;
  ip4_addr_t gw;

  uart_puts("board w5500-evb-pico mac ");
  uart_mac(board_mac);
  uart_puts("\n");

#ifdef BOARD_STATIC_IP
  IP4_ADDR(&ip, BOARD_IP_0, BOARD_IP_1, BOARD_IP_2, BOARD_IP_3);
  IP4_ADDR(&mask, BOARD_MASK_0, BOARD_MASK_1, BOARD_MASK_2, BOARD_MASK_3);
  IP4_ADDR(&gw, BOARD_GW_0, BOARD_GW_1, BOARD_GW_2, BOARD_GW_3);
#else
  ip4_addr_set_zero(&ip);
  ip4_addr_set_zero(&mask);
  ip4_addr_set_zero(&gw);
#endif

  if (netif_add(netif, &ip, &mask, &gw, NULL, w5500_netif_init, ethernet_input) == NULL) {
    return -1;
  }
  netif_set_default(netif);
  netif_set_up(netif);

  last_link_up = -1;
#if LWIP_DHCP
  last_ip_logged = 0u;
#endif
  w5500_poll_link(netif);

#if LWIP_DHCP
  dhcp_set_struct(netif, &w5500_dhcp);
  if (dhcp_start(netif) != ERR_OK) {
    return -1;
  }
  uart_puts("dhcp started\n");
#else
  log_ip_config(netif);
#endif
  return 0;
}
