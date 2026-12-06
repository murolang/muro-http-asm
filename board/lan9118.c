#include "lwip/opt.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/etharp.h"
#include "netif/ethernet.h"

#include <stdint.h>

/* SMSC LAN9118 at 0x40200000. Register behavior matches QEMU hw/net/lan9118.c
   and the LAN9118 data FIFO layout: little-endian words, CRC word after the
   frame, command A bit 13 first segment, bit 12 last segment. */

#define LAN_BASE 0x40200000u

#define RX_DATA 0x00u
#define TX_DATA 0x20u
#define RX_STATUS 0x40u
#define ID_REV 0x50u
#define BYTE_TEST 0x64u
#define TX_CFG 0x70u
#define HW_CFG 0x74u
#define RX_FIFO_INF 0x7cu
#define MAC_CSR_CMD 0xa4u
#define MAC_CSR_DATA 0xa8u

#define MAC_CR 1u
#define MAC_ADDRH 2u
#define MAC_ADDRL 3u

#define MAC_CR_FDPX 0x00100000u
#define MAC_CR_TXEN 0x00000008u
#define MAC_CR_RXEN 0x00000004u

#define TX_ON 2u
#define CMD_A_FIRST 0x00002000u
#define CMD_A_LAST 0x00001000u
#define RX_FILTER_FAIL 0x40000000u

static uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
static uint8_t rx_frame[1520];

static uint32_t lan_rd(uint32_t off) {
  return *(volatile uint32_t *)(LAN_BASE + off);
}

static void lan_wr(uint32_t off, uint32_t value) {
  *(volatile uint32_t *)(LAN_BASE + off) = value;
}

static void mac_write(uint32_t index, uint32_t value) {
  lan_wr(MAC_CSR_DATA, value);
  lan_wr(MAC_CSR_CMD, 0x80000000u | (index & 0xfu));
}

static err_t low_level_output(struct netif *netif, struct pbuf *p) {
  struct pbuf *q;
  uint32_t len;
  uint32_t acc;
  int shift;
  uint16_t i;
  (void)netif;
  len = p->tot_len;
  if (len < 14u || len > 1518u) {
    return ERR_OK;
  }
  lan_wr(TX_DATA, (len & 0x7ffu) | CMD_A_FIRST | CMD_A_LAST);
  lan_wr(TX_DATA, len & 0x7ffu);
  acc = 0u;
  shift = 0;
  for (q = p; q != NULL; q = q->next) {
    const uint8_t *bytes = (const uint8_t *)q->payload;
    for (i = 0; i < q->len; i++) {
      acc |= (uint32_t)bytes[i] << shift;
      shift += 8;
      if (shift == 32) {
        lan_wr(TX_DATA, acc);
        acc = 0u;
        shift = 0;
      }
    }
  }
  if (shift != 0) {
    lan_wr(TX_DATA, acc);
  }
  return ERR_OK;
}

/* Returns the frame length, or 0 when the FIFO is empty or the frame is dropped. */
static uint32_t lan_rx_frame(uint8_t *frame, uint32_t cap) {
  uint32_t info;
  uint32_t status;
  uint32_t flen;
  uint32_t size;
  uint32_t words;
  uint32_t i;
  uint32_t got;
  int drop;
  info = lan_rd(RX_FIFO_INF);
  if ((info >> 16) == 0u) {
    return 0u;
  }
  status = lan_rd(RX_STATUS);
  flen = (status >> 16) & 0x3fffu;
  if (flen < 4u) {
    return 0u;
  }
  size = flen - 4u;
  words = ((size + 3u) >> 2) + 1u;
  drop = ((status & RX_FILTER_FAIL) != 0u) || size < 14u || size > cap;
  got = 0u;
  for (i = 0; i < words; i++) {
    uint32_t word = lan_rd(RX_DATA);
    uint32_t b;
    if (!drop) {
      for (b = 0; b < 4u && got < size; b++) {
        frame[got] = (uint8_t)(word & 0xffu);
        word >>= 8;
        got++;
      }
    }
  }
  if (drop) {
    return 0u;
  }
  return size;
}

void lan9118_poll(struct netif *netif) {
  uint32_t n;
  struct pbuf *p;
  for (;;) {
    n = lan_rx_frame(rx_frame, sizeof rx_frame);
    if (n == 0u) {
      return;
    }
    p = pbuf_alloc(PBUF_RAW, (u16_t)n, PBUF_POOL);
    if (p == NULL) {
      return;
    }
    pbuf_take(p, rx_frame, (u16_t)n);
    if (netif->input(p, netif) != ERR_OK) {
      pbuf_free(p);
    }
  }
}

static err_t lan_netif_init(struct netif *netif) {
  netif->hwaddr_len = 6;
  netif->hwaddr[0] = mac[0];
  netif->hwaddr[1] = mac[1];
  netif->hwaddr[2] = mac[2];
  netif->hwaddr[3] = mac[3];
  netif->hwaddr[4] = mac[4];
  netif->hwaddr[5] = mac[5];
  netif->mtu = 1500;
  netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_LINK_UP;
  netif->output = etharp_output;
  netif->linkoutput = low_level_output;
  if (lan_rd(BYTE_TEST) != 0x87654321u) {
    return ERR_IF;
  }
  (void)lan_rd(ID_REV);
  lan_wr(HW_CFG, 1u);
  lan_wr(TX_CFG, TX_ON);
  mac_write(MAC_ADDRL, (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) | ((uint32_t)mac[2] << 16) |
                            ((uint32_t)mac[3] << 24));
  mac_write(MAC_ADDRH, (uint32_t)mac[4] | ((uint32_t)mac[5] << 8));
  /* BCAST stays clear so ARP broadcasts are accepted. PRMS stays clear. */
  mac_write(MAC_CR, MAC_CR_TXEN | MAC_CR_RXEN | MAC_CR_FDPX);
  return ERR_OK;
}

int lan9118_bringup(struct netif *netif) {
  ip4_addr_t ip;
  ip4_addr_t mask;
  ip4_addr_t gw;
  IP4_ADDR(&ip, 10, 0, 2, 15);
  IP4_ADDR(&mask, 255, 255, 255, 0);
  IP4_ADDR(&gw, 10, 0, 2, 2);
  if (netif_add(netif, &ip, &mask, &gw, NULL, lan_netif_init, ethernet_input) == NULL) {
    return -1;
  }
  netif_set_default(netif);
  netif_set_up(netif);
  netif_set_link_up(netif);
  return 0;
}
