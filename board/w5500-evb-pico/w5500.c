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
#include "w5500_core.h"

#include <stddef.h>
#include <stdint.h>

/* WIZnet W5500 lwIP netif adapter for W5500-EVB-Pico over w5500_core.c.
   Zero heap; RX copies directly into allocated pbuf chains without a static
   1520-byte staging buffer.

   Default MAC is locally administered 02:4d:55:52:4f:01 ("MURO"+01). Two
   boards on the same LAN must be built with distinct MAC=xx:xx:xx:xx:xx:xx
   overrides to avoid address conflicts. */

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

/* At 15.625 MHz SPI0, each 1-byte register poll takes ~4-6 us. 4000 polls
   bounds a worst-case stalled TX or command wait to ~16-24 ms while still
   allowing >10x the wire time of a 1518-byte frame even on 10 Mbps Ethernet. */
#define W5500_CMD_WAIT_N     4000u
#define W5500_TX_WAIT_N      4000u
#define W5500_LINK_POLL_MS   250u
#define W5500_RX_BUDGET      8u
#define W5500_RX_OOM_DROP    4u
#define W5500_MAX_FRAME      1520u
#define W5500_MAX_CHUNKS     16u
#define W5500_INIT_RETRIES   3u

static const uint8_t board_mac[6] = {
  (uint8_t)BOARD_MAC_0, (uint8_t)BOARD_MAC_1, (uint8_t)BOARD_MAC_2,
  (uint8_t)BOARD_MAC_3, (uint8_t)BOARD_MAC_4, (uint8_t)BOARD_MAC_5
};

#if LWIP_DHCP
static struct dhcp w5500_dhcp;
static uint32_t last_ip_logged;
#endif
static uint32_t last_link_ms;
static int last_link_up = -1;
static struct w5500_rx_state rx_state;

static void hw_cs_low(void *ctx) {
  (void)ctx;
  spi0_cs_low();
}

static void hw_cs_high(void *ctx) {
  (void)ctx;
  spi0_cs_high();
}

static void hw_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
  (void)ctx;
  spi0_xfer(tx, rx, len);
}

static const struct w5500_spi w5500_bus = {
  hw_cs_low,
  hw_cs_high,
  hw_xfer,
  NULL,
  W5500_CMD_WAIT_N,
  W5500_TX_WAIT_N
};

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
  struct w5500_chunk chunks[W5500_MAX_CHUNKS];
  struct pbuf *q;
  size_t n = 0u;
  int rc;
  (void)netif;

  for (q = p; q != NULL; q = q->next) {
    if (q->len == 0u) {
      continue;
    }
    if (n >= W5500_MAX_CHUNKS) {
      LINK_STATS_INC(link.err);
      return ERR_MEM;
    }
    chunks[n].data = (const uint8_t *)q->payload;
    chunks[n].len = q->len;
    n++;
  }

  rc = w5500_core_send(&w5500_bus, chunks, n, p->tot_len);
  if (rc == W5500_OK) {
    return ERR_OK;
  }
  LINK_STATS_INC(link.err);
  if (rc == W5500_ERR_ARG) {
    return ERR_ARG;
  }
  if (rc == W5500_ERR_SPACE) {
    return ERR_MEM;
  }
  return ERR_IF;
}

static void w5500_poll_link(struct netif *netif) {
  uint32_t now = sys_now();
  int up;
  if (last_link_up >= 0 && (uint32_t)(now - last_link_ms) < W5500_LINK_POLL_MS) {
    return;
  }
  last_link_ms = now;
  up = w5500_core_link_up(&w5500_bus);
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

static void *rx_pbuf_alloc(void *ctx, uint16_t len) {
  (void)ctx;
  return pbuf_alloc(PBUF_RAW, len, PBUF_POOL);
}

static void *rx_pbuf_next_seg(void *ctx, void *buf, void *iter,
                              uint8_t **data_out, uint16_t *len_out) {
  struct pbuf *q = (iter == NULL) ? (struct pbuf *)buf : ((struct pbuf *)iter)->next;
  (void)ctx;
  if (q == NULL) {
    return NULL;
  }
  *data_out = (uint8_t *)q->payload;
  *len_out = q->len;
  return q;
}

static void rx_pbuf_deliver(void *ctx, void *buf) {
  struct netif *netif = (struct netif *)ctx;
  struct pbuf *p = (struct pbuf *)buf;
  if (netif->input(p, netif) != ERR_OK) {
    pbuf_free(p);
  }
}

static void rx_pbuf_free(void *ctx, void *buf) {
  (void)ctx;
  pbuf_free((struct pbuf *)buf);
}

static void rx_pbuf_drop(void *ctx, int reason) {
  (void)ctx;
  if (reason == W5500_DROP_OOM) {
    LINK_STATS_INC(link.memerr);
    LINK_STATS_INC(link.drop);
  } else if (reason == W5500_DROP_COMMIT) {
    LINK_STATS_INC(link.err);
  } else {
    LINK_STATS_INC(link.drop);
  }
}

void board_net_poll(struct netif *netif) {
  struct w5500_rx_ops rx_ops;

  w5500_poll_link(netif);

  rx_ops.alloc = rx_pbuf_alloc;
  rx_ops.next_seg = rx_pbuf_next_seg;
  rx_ops.deliver = rx_pbuf_deliver;
  rx_ops.free_buf = rx_pbuf_free;
  rx_ops.drop = rx_pbuf_drop;
  rx_ops.ctx = netif;
  (void)w5500_core_rx_poll(&w5500_bus, &rx_ops, &rx_state,
                           W5500_MAX_FRAME, W5500_RX_BUDGET, W5500_RX_OOM_DROP);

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
  uint32_t attempt;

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

  for (attempt = 1u; attempt <= W5500_INIT_RETRIES; attempt++) {
    uint8_t ver = 0u;
    int rc;
    /* Hardware reset pulse on GP20 (RSTn active low >= 500 us, wait >= 1 ms). */
    spi0_rst_low();
    rp2040_delay_ms(2u);
    spi0_rst_high();
    rp2040_delay_ms(50u);

    rc = w5500_core_init(&w5500_bus, board_mac, &ver);
    if (rc == W5500_OK) {
      return ERR_OK;
    }
    uart_puts("w5500 init fail try ");
    uart_u32(attempt);
    uart_puts(" rc -");
    uart_u32((uint32_t)(-rc));
    uart_puts(" ver 0x");
    uart_hex8(ver);
    uart_puts("\n");
  }
  return ERR_IF;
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
  rx_state.oom_streak = 0u;
#if LWIP_DHCP
  last_ip_logged = 0u;
#endif
  w5500_poll_link(netif);

#if LWIP_DHCP
  dhcp_set_struct(netif, &w5500_dhcp);
  if (dhcp_start(netif) != ERR_OK) {
    uart_puts("w5500 dhcp_start fail\n");
    return -1;
  }
  uart_puts("dhcp started\n");
#else
  log_ip_config(netif);
#endif
  return 0;
}
