/* Host check of the LAN9118 word counts. QEMU's lan9118_receive drops a
   frame shorter than 14 bytes or at least 2048 bytes before the FIFO, and
   it drops a filter miss unless MAC_CR.RXALL is set. SLiRP will not deliver
   those frames either. A frame of 1519 to 2047 bytes would reach the
   FIFO, and it needs a second netdev beside user-mode hostfwd. The
   short, failed, and oversized plans are checked here. */

#include "lan_frame.h"

#include <stdio.h>
#include <stdlib.h>

static int fails;

static void expect_eq(const char *name, uint32_t got, uint32_t want) {
  if (got != want) {
    fprintf(stderr, "FAIL %s got %u want %u\n", name, got, want);
    fails++;
  }
}

static void expect_keep(const char *name, struct lan_rx_plan plan, int keep) {
  if (plan.keep != keep) {
    fprintf(stderr, "FAIL %s keep %d want %d (words %u size %u)\n", name, plan.keep, keep, plan.words,
            plan.size);
    fails++;
  }
}

int main(void) {
  struct lan_rx_plan plan;
  uint32_t size;
  const uint32_t cap = 1520u;

  plan = lan_rx_plan(0u, cap);
  expect_eq("flen0 words", plan.words, 0u);
  expect_keep("flen0", plan, LAN_RX_DROP);

  plan = lan_rx_plan(1u << 16, cap);
  expect_eq("flen1 words", plan.words, 1u);
  expect_keep("flen1", plan, LAN_RX_DROP);

  plan = lan_rx_plan(3u << 16, cap);
  expect_eq("flen3 words", plan.words, 1u);
  expect_keep("flen3", plan, LAN_RX_DROP);

  /* 14 byte frame. QEMU status length is 18, data words are 5. */
  plan = lan_rx_plan(18u << 16, cap);
  expect_eq("min words", plan.words, 5u);
  expect_eq("min size", plan.size, 14u);
  expect_keep("min", plan, LAN_RX_KEEP);

  plan = lan_rx_plan((18u << 16) | LAN_RX_FILTER_FAIL, cap);
  expect_eq("filter words", plan.words, 5u);
  expect_keep("filter", plan, LAN_RX_DROP);

  plan = lan_rx_plan((18u << 16) | LAN_RX_STS_CRC_ERR, cap);
  expect_eq("crc words", plan.words, 5u);
  expect_keep("crc", plan, LAN_RX_DROP);

  plan = lan_rx_plan((18u << 16) | LAN_RX_STS_ES, cap);
  expect_keep("es", plan, LAN_RX_DROP);

  plan = lan_rx_plan((18u << 16) | LAN_RX_STS_LEN_ERR, cap);
  expect_keep("lenerr", plan, LAN_RX_DROP);

  /* Broadcast bit 13 is not an error. */
  plan = lan_rx_plan((18u << 16) | 0x2000u, cap);
  expect_keep("bcast", plan, LAN_RX_KEEP);

  /* 13 byte payload is a runt. flen 17, words (17+3)>>2 = 5. */
  plan = lan_rx_plan(17u << 16, cap);
  expect_eq("runt words", plan.words, 5u);
  expect_eq("runt size", plan.size, 13u);
  expect_keep("runt", plan, LAN_RX_DROP);

  plan = lan_rx_plan((1520u + 4u) << 16, cap);
  expect_keep("cap", plan, LAN_RX_KEEP);
  plan = lan_rx_plan((1521u + 4u) << 16, cap);
  expect_eq("over words", plan.words, lan_rx_words(1525u));
  expect_keep("over", plan, LAN_RX_DROP);

  for (size = 14u; size <= 1518u; size++) {
    uint32_t flen = size + 4u;
    uint32_t qemu_words = ((size + 3u) >> 2) + 1u;
    plan = lan_rx_plan(flen << 16, cap);
    if (plan.words != qemu_words || plan.keep != LAN_RX_KEEP || plan.size != size) {
      fprintf(stderr, "FAIL size %u words %u qemu %u keep %d\n", size, plan.words, qemu_words, plan.keep);
      fails++;
      break;
    }
  }

  expect_eq("tx14", lan_tx_words(14u), 2u + 4u);
  expect_eq("tx64", lan_tx_words(64u), 2u + 16u);
  expect_eq("tx1518", lan_tx_words(1518u), 2u + ((1518u + 3u) >> 2));

  if (fails != 0) {
    fprintf(stderr, "FAIL lan-rx %d\n", fails);
    return 1;
  }
  printf("PASS lan-rx\n");
  return 0;
}
