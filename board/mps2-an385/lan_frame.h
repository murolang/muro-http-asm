#ifndef LAN_FRAME_H
#define LAN_FRAME_H

#include <stdint.h>

/* Pure RX and TX sizing for the LAN9118 FIFOs.
   No registers. The driver and the host test both use this.

   QEMU hw/net/lan9118.c stores the frame length plus 4 (the CRC) in
   status bits 29:16, and pushes ((payload + 3) >> 2) + 1 data words
   when RX_CFG offset and end alignment are 0. That word count is
   (status_length + 3) >> 2. A length under 4 still names those words
   (0 when the length is 0, otherwise 1). The status pop has to be
   followed by a read of every one of them.

   TX_FIFO_INF.TDFREE in that model is tx_fifo_size minus the number of
   TX_DATA writes, so it counts words. The datasheet text says bytes.
   This image targets the QEMU model and compares words. */

#define LAN_RX_FILTER_FAIL 0x40000000u
#define LAN_RX_STS_ES 0x00008000u
#define LAN_RX_STS_LEN_ERR 0x00001000u
#define LAN_RX_STS_CRC_ERR 0x00000002u
#define LAN_RX_STS_BAD (LAN_RX_STS_ES | LAN_RX_STS_LEN_ERR | LAN_RX_STS_CRC_ERR)

#define LAN_TX_STS_ES 0x00008000u

enum { LAN_RX_DROP = 0, LAN_RX_KEEP = 1 };

struct lan_rx_plan {
  uint32_t words;
  uint32_t size;
  int keep;
};

static inline uint32_t lan_rx_words(uint32_t pkt_len) { return (pkt_len + 3u) >> 2; }

static inline struct lan_rx_plan lan_rx_plan(uint32_t status, uint32_t cap) {
  struct lan_rx_plan plan;
  uint32_t flen = (status >> 16) & 0x3fffu;
  plan.words = lan_rx_words(flen);
  plan.size = 0u;
  plan.keep = LAN_RX_DROP;
  if (flen < 4u) {
    return plan;
  }
  plan.size = flen - 4u;
  if ((status & (LAN_RX_FILTER_FAIL | LAN_RX_STS_BAD)) != 0u || plan.size < 14u ||
      plan.size > cap) {
    return plan;
  }
  plan.keep = LAN_RX_KEEP;
  return plan;
}

/* Two command words, then the payload rounded up to words. */
static inline uint32_t lan_tx_words(uint32_t len) { return 2u + ((len + 3u) >> 2); }

#endif
