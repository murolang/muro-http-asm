#include "lwip/opt.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/etharp.h"
#include "lwip/stats.h"
#include "netif/ethernet.h"

#include "board.h"
#include "lan_frame.h"

#include <stdint.h>

/* SMSC LAN9118 at 0x40200000. Register behavior matches QEMU hw/net/lan9118.c
   and the LAN9118 data FIFO layout: little-endian words, CRC word after the
   frame, command A bit 13 first segment, bit 12 last segment.

   Every RX status pop is followed by a drain of lan_rx_plan().words from
   RX_DATA. That includes a short length, a filter failure, an error status,
   and a frame that does not fit the buffer. Leaving those words unread
   makes the next status describe the wrong bytes.

   RX_DP_CTRL bit 31 is the hardware fast-forward. QEMU's write of that bit
   advances the data head and does not decrement rx_fifo_used or clear
   rxp_size, so the next pop is misaligned. The driver drains the word
   count instead. RX_CFG stays 0, which is the offset QEMU's word count
   assumes. */

#define LAN_BASE 0x40200000u

#define RX_DATA 0x00u
#define TX_DATA 0x20u
#define RX_STATUS 0x40u
#define TX_STATUS 0x48u
#define ID_REV 0x50u
#define BYTE_TEST 0x64u
#define TX_CFG 0x70u
#define HW_CFG 0x74u
#define RX_FIFO_INF 0x7cu
#define TX_FIFO_INF 0x80u
#define PMT_CTRL 0x84u
#define MAC_CSR_CMD 0xa4u
#define MAC_CSR_DATA 0xa8u

#define MAC_CR 1u
#define MAC_ADDRH 2u
#define MAC_ADDRL 3u

#define MAC_CR_FDPX 0x00100000u
#define MAC_CR_TXEN 0x00000008u
#define MAC_CR_RXEN 0x00000004u

#define HW_CFG_SRST 0x00000001u
#define PMT_READY 0x00000001u
#define MAC_CSR_BUSY 0x80000000u
#define MAC_CSR_READ 0x40000000u

#define TX_ON 2u
#define CMD_A_FIRST 0x00002000u
#define CMD_A_LAST 0x00001000u

/* Bringup and FIFO waits. QEMU completes these on the first read. A
   stuck bit returns an error instead of spinning. */
#define LAN_WAIT_N 10000u
#define LAN_TX_STATUS_N 512u

static uint8_t mac[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
static uint8_t rx_frame[1520];

static uint32_t lan_rd(uint32_t off) { return *(volatile uint32_t *)(LAN_BASE + off); }

static void lan_wr(uint32_t off, uint32_t value) { *(volatile uint32_t *)(LAN_BASE + off) = value; }

static int lan_wait_clear(uint32_t off, uint32_t mask) {
  uint32_t i;
  for (i = 0u; i < LAN_WAIT_N; i++) {
    if ((lan_rd(off) & mask) == 0u) {
      return 0;
    }
  }
  return -1;
}

static void tx_status_drain(void) {
  uint32_t n;
  for (n = 0u; n < LAN_TX_STATUS_N; n++) {
    uint32_t inf = lan_rd(TX_FIFO_INF);
    uint32_t st;
    /* QEMU shifts the full used count by 16. Bits 31:16 are that count.
       The datasheet field TXSUSED is bits 23:16. Either way a zero top
       half means the status FIFO is empty. */
    if ((inf >> 16) == 0u) {
      return;
    }
    st = lan_rd(TX_STATUS);
    if ((st & LAN_TX_STS_ES) != 0u) {
      LINK_STATS_INC(link.err);
    }
  }
}

static err_t tx_wait_space(uint32_t words) {
  uint32_t i;
  for (i = 0u; i < LAN_WAIT_N; i++) {
    uint32_t free;
    tx_status_drain();
    free = lan_rd(TX_FIFO_INF) & 0xffffu;
    if (free >= words) {
      return ERR_OK;
    }
  }
  return ERR_MEM;
}

static int mac_wait_idle(void) { return lan_wait_clear(MAC_CSR_CMD, MAC_CSR_BUSY); }

static int mac_write(uint32_t index, uint32_t value) {
  if (mac_wait_idle() != 0) {
    return -1;
  }
  lan_wr(MAC_CSR_DATA, value);
  lan_wr(MAC_CSR_CMD, MAC_CSR_BUSY | (index & 0xffu));
  if (mac_wait_idle() != 0) {
    return -1;
  }
  return 0;
}

static err_t low_level_output(struct netif *netif, struct pbuf *p) {
  struct pbuf *q;
  uint32_t len;
  uint32_t acc;
  uint32_t words;
  int shift;
  uint16_t i;
  err_t space;
  (void)netif;
  len = p->tot_len;
  if (len < 14u || len > 1518u) {
    LINK_STATS_INC(link.err);
    return ERR_ARG;
  }
  words = lan_tx_words(len);
  space = tx_wait_space(words);
  if (space != ERR_OK) {
    LINK_STATS_INC(link.err);
    return space;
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
  tx_status_drain();
  return ERR_OK;
}

static void lan_rx_read(uint8_t *frame, uint32_t size, uint32_t words, int keep) {
  uint32_t got = 0u;
  uint32_t i;
  for (i = 0u; i < words; i++) {
    uint32_t word = lan_rd(RX_DATA);
    uint32_t b;
    if (keep) {
      for (b = 0u; b < 4u && got < size; b++) {
        frame[got] = (uint8_t)(word & 0xffu);
        word >>= 8;
        got++;
      }
    }
  }
}

/* 1 and *out_n set: a frame was copied. 0: the FIFO is empty.
   -1: a frame was discarded after its data words were read. */
static int lan_rx_take(uint8_t *frame, uint32_t cap, uint32_t *out_n) {
  uint32_t info;
  uint32_t status;
  struct lan_rx_plan plan;
  info = lan_rd(RX_FIFO_INF);
  if ((info >> 16) == 0u) {
    return 0;
  }
  status = lan_rd(RX_STATUS);
  plan = lan_rx_plan(status, cap);
  lan_rx_read(frame, plan.size, plan.words, plan.keep == LAN_RX_KEEP);
  if (plan.keep != LAN_RX_KEEP) {
    return -1;
  }
  *out_n = plan.size;
  return 1;
}

void board_net_poll(struct netif *netif) {
  for (;;) {
    uint32_t n = 0u;
    struct pbuf *p;
    int rc = lan_rx_take(rx_frame, sizeof rx_frame, &n);
    if (rc == 0) {
      return;
    }
    if (rc < 0) {
      continue;
    }
    p = pbuf_alloc(PBUF_RAW, (u16_t)n, PBUF_POOL);
    if (p == NULL) {
      /* The frame was copied and its FIFO words are already consumed.
         The pool is empty, so this frame is dropped. Returning stops
         this poll; the next call starts at the next frame. */
      return;
    }
    pbuf_take(p, rx_frame, (u16_t)n);
    if (netif->input(p, netif) != ERR_OK) {
      pbuf_free(p);
    }
  }
}

static err_t lan_netif_init(struct netif *netif) {
  uint32_t i;
  int ready;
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
  lan_wr(HW_CFG, HW_CFG_SRST);
  if (lan_wait_clear(HW_CFG, HW_CFG_SRST) != 0) {
    return ERR_IF;
  }
  /* QEMU's lan9118_reset preserves PMT_CTRL bits 0, 2, and 6 and never
     sets READY, so the bit stays clear. Real silicon sets it once SRST
     has cleared. Wait the bound, and keep going when the model has no
     latch. A later bringup step still fails if the MAC CSR stays busy. */
  ready = 0;
  for (i = 0u; i < LAN_WAIT_N; i++) {
    if ((lan_rd(PMT_CTRL) & PMT_READY) != 0u) {
      ready = 1;
      break;
    }
  }
  (void)ready;
  lan_wr(TX_CFG, TX_ON);
  if (mac_write(MAC_ADDRL, (uint32_t)mac[0] | ((uint32_t)mac[1] << 8) | ((uint32_t)mac[2] << 16) |
                               ((uint32_t)mac[3] << 24)) != 0) {
    return ERR_IF;
  }
  if (mac_write(MAC_ADDRH, (uint32_t)mac[4] | ((uint32_t)mac[5] << 8)) != 0) {
    return ERR_IF;
  }
  /* BCAST stays clear so ARP broadcasts are accepted. PRMS stays clear. */
  if (mac_write(MAC_CR, MAC_CR_TXEN | MAC_CR_RXEN | MAC_CR_FDPX) != 0) {
    return ERR_IF;
  }
  return ERR_OK;
}

int board_net_bringup(struct netif *netif) {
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
