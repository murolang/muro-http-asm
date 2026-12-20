/* Host unit tests for board/w5500-evb-pico/w5500_frame.h:
   - SPI control-byte and 3-byte address/control header encoding
   - MACRAW 2-byte big-endian length header planning (keep, drop, flush, empty)
   - Simulated 16 KiB circular RX/TX ring across 16-bit pointer wraparound. */

#include "w5500_frame.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *msg) {
  fprintf(stderr, "FAIL test-w5500: %s\n", msg);
  exit(1);
}

#define CHECK(cond) do { if (!(cond)) die(#cond); } while (0)

struct mock_ring {
  uint8_t mem[16384];
  uint16_t wr;
  uint16_t rd;
};

static uint16_t ring_used(const struct mock_ring *r) {
  return (uint16_t)(r->wr - r->rd);
}

static void ring_push_bytes(struct mock_ring *r, const uint8_t *src, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    r->mem[r->wr & 0x3FFFu] = src[i];
    r->wr++;
  }
}

static void ring_push_macraw(struct mock_ring *r, const uint8_t *frame, uint16_t len) {
  uint16_t raw_len = (uint16_t)(len + 2u);
  uint8_t hdr[2];
  hdr[0] = (uint8_t)(raw_len >> 8);
  hdr[1] = (uint8_t)(raw_len & 0xFFu);
  ring_push_bytes(r, hdr, 2u);
  ring_push_bytes(r, frame, len);
}

static void ring_read_at(const struct mock_ring *r, uint16_t addr, uint8_t *dst, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    dst[i] = r->mem[(uint16_t)(addr + i) & 0x3FFFu];
  }
}

static int ring_take(struct mock_ring *r, uint8_t *out, uint16_t cap, uint16_t *out_n) {
  uint16_t rsr = ring_used(r);
  uint8_t hdr[2];
  uint16_t raw_len;
  struct w5500_rx_plan plan;
  if (rsr < 2u) {
    return W5500_RX_EMPTY;
  }
  ring_read_at(r, r->rd, hdr, 2u);
  raw_len = w5500_be16(hdr);
  plan = w5500_rx_plan(rsr, raw_len, cap);
  if (plan.action == W5500_RX_KEEP) {
    ring_read_at(r, w5500_ptr_add(r->rd, 2u), out, plan.frame_len);
    *out_n = plan.frame_len;
  }
  r->rd = w5500_ptr_add(r->rd, plan.advance);
  return plan.action;
}

int main(void) {
  uint8_t hdr[3];
  struct w5500_rx_plan p;

  /* 1. SPI control bytes and headers (VDM mode OM=00). */
  CHECK(w5500_ctrl_byte(W5500_BSB_COMMON, 0) == 0x00u);
  CHECK(w5500_ctrl_byte(W5500_BSB_COMMON, 1) == 0x04u);
  CHECK(w5500_ctrl_byte(W5500_BSB_S0_REG, 0) == 0x08u);
  CHECK(w5500_ctrl_byte(W5500_BSB_S0_REG, 1) == 0x0Cu);
  CHECK(w5500_ctrl_byte(W5500_BSB_S0_TX, 1) == 0x14u);
  CHECK(w5500_ctrl_byte(W5500_BSB_S0_RX, 0) == 0x18u);
  CHECK(W5500_BSB_Sn_REG(1) == 0x05u);
  CHECK(W5500_BSB_Sn_REG(7) == 0x1Du);

  w5500_spi_hdr(0x1234u, W5500_BSB_S0_TX, 1, hdr);
  CHECK(hdr[0] == 0x12u && hdr[1] == 0x34u && hdr[2] == 0x14u);

  /* 2. Pointer wraparound and TX bounds. */
  CHECK(w5500_ptr_add(0xFFFFu, 1u) == 0x0000u);
  CHECK(w5500_ptr_add(0xFFFEu, 10u) == 0x0008u);
  CHECK(!w5500_tx_len_ok(0u));
  CHECK(!w5500_tx_len_ok(13u));
  CHECK(w5500_tx_len_ok(14u));
  CHECK(w5500_tx_len_ok(1518u));
  CHECK(!w5500_tx_len_ok(1519u));

  /* 3. MACRAW RX planner edge cases. */
  p = w5500_rx_plan(0u, 0u, 1520u);
  CHECK(p.action == W5500_RX_EMPTY && p.advance == 0u);
  p = w5500_rx_plan(1u, 10u, 1520u);
  CHECK(p.action == W5500_RX_EMPTY && p.advance == 0u);

  /* Corrupt raw_len (< 2 or > rsr) must flush all rsr bytes. */
  p = w5500_rx_plan(64u, 0u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);
  p = w5500_rx_plan(64u, 1u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);
  p = w5500_rx_plan(64u, 65u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);

  /* Short frames (< 14 B Ethernet header) are dropped cleanly with exact advance. */
  p = w5500_rx_plan(100u, 2u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 0u && p.advance == 2u);
  p = w5500_rx_plan(100u, 15u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 13u && p.advance == 15u);

  /* Exact minimum (14 B) and exact cap (1520 B) frames are kept. */
  p = w5500_rx_plan(100u, 16u, 1520u);
  CHECK(p.action == W5500_RX_KEEP && p.frame_len == 14u && p.advance == 16u);
  p = w5500_rx_plan(1600u, 1522u, 1520u);
  CHECK(p.action == W5500_RX_KEEP && p.frame_len == 1520u && p.advance == 1522u);

  /* One byte over cap is dropped while still advancing past the whole packet. */
  p = w5500_rx_plan(1600u, 1523u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 1521u && p.advance == 1523u);

  /* 4. Circular 16 KiB RX ring simulation across 0xFFFF -> 0x0000 wraparound. */
  {
    struct mock_ring r;
    uint8_t f1[60], f_short[8], f_big[1522], f2[128], got[1520];
    uint16_t got_n = 0;
    size_t i;

    memset(&r, 0, sizeof r);
    r.wr = 0xFFDCu; /* 36 bytes before 16-bit wraparound */
    r.rd = 0xFFDCu;

    for (i = 0; i < sizeof f1; i++) f1[i] = (uint8_t)(0x10u + i);
    for (i = 0; i < sizeof f_short; i++) f_short[i] = 0xAAu;
    for (i = 0; i < sizeof f_big; i++) f_big[i] = (uint8_t)(i & 0xFFu);
    for (i = 0; i < sizeof f2; i++) f2[i] = (uint8_t)(0x80u + i);

    ring_push_macraw(&r, f1, (uint16_t)sizeof f1);         /* wraps 0xFFFF -> 0x001A */
    ring_push_macraw(&r, f_short, (uint16_t)sizeof f_short);
    ring_push_macraw(&r, f_big, (uint16_t)sizeof f_big);   /* > 1520 cap -> drop */
    ring_push_macraw(&r, f2, (uint16_t)sizeof f2);

    CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_KEEP);
    CHECK(got_n == sizeof f1 && memcmp(got, f1, sizeof f1) == 0);

    CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_DROP);
    CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_DROP);

    CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_KEEP);
    CHECK(got_n == sizeof f2 && memcmp(got, f2, sizeof f2) == 0);

    CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_EMPTY);
    CHECK(ring_used(&r) == 0u);

    /* Corrupt header recovery: flush clears ring back to empty. */
    {
      uint8_t bad_hdr[6] = {0x12u, 0x34u, 0xDEu, 0xADu, 0xBEu, 0xEFu};
      ring_push_bytes(&r, bad_hdr, sizeof bad_hdr);
      CHECK(ring_take(&r, got, sizeof got, &got_n) == W5500_RX_FLUSH);
      CHECK(ring_used(&r) == 0u);
    }
  }

  printf("PASS w5500\n");
  return 0;
}
