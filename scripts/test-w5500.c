/* Host unit tests for board/w5500-evb-pico/w5500_frame.h and w5500_core.c:
   - Pure framing helpers (SPI control byte, 3-byte header, wraparound, RX plan)
   - Byte-level W5500 SPI slave emulator exercising the real w5500_core.c
     driver: init order (Sockets 1-7 zeroed before Socket 0 = 16 KiB),
     VERSIONR/MR/OPEN failures, link sense, chunked TX across 16-bit wraparound
     with Sn_IR.SEND_OK polling and clearing, torn 16-bit counter reads,
     RX peek without advancing Sn_RX_RD (OOM preservation), payload read at
     rd + 2 before Sn_RX_RD + RECV commit, and corrupt-header flush recovery. */

#include "w5500_core.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char *msg, int line) {
  fprintf(stderr, "FAIL test-w5500:%d: %s\n", line, msg);
  exit(1);
}

#define CHECK(cond) do { if (!(cond)) die(#cond, __LINE__); } while (0)

struct mock_w5500 {
  /* SPI frame decoder state */
  int cs_active;
  uint8_t hdr[3];
  size_t hdr_pos;
  uint16_t cur_addr;
  uint8_t cur_bsb;
  int cur_write;

  /* Common registers */
  uint8_t versionr;
  uint8_t mr;
  uint8_t shar[6];
  uint8_t phycfgr;
  int mr_rst_polls;
  int stick_mr_rst;

  /* Socket 0..7 buffer sizes (KiB) and peak-sum invariant trackers */
  uint8_t rxbuf_kb[8];
  uint8_t txbuf_kb[8];
  unsigned max_rx_kb_sum;
  unsigned max_tx_kb_sum;

  /* Socket 0 registers and 16 KiB circular SRAM rings */
  uint8_t s0_mr;
  uint8_t s0_cr;
  uint8_t s0_ir;
  uint8_t s0_sr;
  uint16_t s0_tx_fsr;
  uint16_t s0_tx_rd;
  uint16_t s0_tx_wr;
  uint16_t s0_rx_rsr;
  uint16_t s0_rx_rd;
  uint16_t s0_rx_rd_committed;
  uint16_t s0_rx_wr;
  uint8_t tx_buf[16384];
  uint8_t rx_buf[16384];

  /* Fault/timing injection and observation counters */
  int fail_open;
  int stick_cr;
  int cr_clear_polls;
  int fsr_tear_reads;
  int fsr_busy_reads;
  int rsr_tear_reads;
  int tx_pending;
  int tx_delay_polls;
  int send_ok_delay;
  int inject_tx_timeout;
  int inject_tx_hang;
  int inject_stale_ir_after_reset;
  unsigned send_cmd_count;
  unsigned send_ok_polls_seen;
  unsigned recv_cmd_count;
  int saw_send_with_stale_ir;

  /* Last transmitted Ethernet frame captured on Sn_CR = SEND */
  uint8_t last_tx[1600];
  uint16_t last_tx_len;
};

static unsigned sum8(const uint8_t v[8]) {
  unsigned s = 0u;
  size_t i;
  for (i = 0u; i < 8u; i++) {
    s += v[i];
  }
  return s;
}

static void mock_soft_reset(struct mock_w5500 *m) {
  size_t i;
  m->mr = (m->stick_mr_rst || m->mr_rst_polls > 0) ? W5500_MR_RST : 0u;
  memset(m->shar, 0, sizeof m->shar);
  for (i = 0u; i < 8u; i++) {
    m->rxbuf_kb[i] = 2u;
    m->txbuf_kb[i] = 2u;
  }
  m->max_rx_kb_sum = sum8(m->rxbuf_kb);
  m->max_tx_kb_sum = sum8(m->txbuf_kb);
  m->s0_mr = 0u;
  m->s0_cr = 0u;
  m->s0_ir = m->inject_stale_ir_after_reset ? W5500_Sn_IR_ALL : 0u;
  m->s0_sr = 0u;
  m->s0_tx_fsr = 2048u;
  m->s0_tx_rd = 0u;
  m->s0_tx_wr = 0u;
  m->s0_rx_rsr = 0u;
  m->s0_rx_rd = 0u;
  m->s0_rx_rd_committed = 0u;
  m->s0_rx_wr = 0u;
  m->tx_pending = 0;
}

static void mock_init_state(struct mock_w5500 *m) {
  memset(m, 0, sizeof *m);
  m->versionr = W5500_VERSION_ID;
  mock_soft_reset(m);
}

static void mock_rx_push_bytes(struct mock_w5500 *m, const uint8_t *src, size_t n) {
  size_t i;
  for (i = 0u; i < n; i++) {
    m->rx_buf[m->s0_rx_wr & 0x3FFFu] = src[i];
    m->s0_rx_wr++;
  }
  m->s0_rx_rsr = (uint16_t)(m->s0_rx_wr - m->s0_rx_rd_committed);
  m->s0_ir |= W5500_Sn_IR_RECV;
}

static void mock_rx_push_macraw(struct mock_w5500 *m, const uint8_t *frame, uint16_t len) {
  uint16_t raw_len = (uint16_t)(len + 2u);
  uint8_t hdr[2];
  hdr[0] = (uint8_t)(raw_len >> 8);
  hdr[1] = (uint8_t)(raw_len & 0xFFu);
  mock_rx_push_bytes(m, hdr, 2u);
  mock_rx_push_bytes(m, frame, len);
}

static void mock_cs_low(void *ctx) {
  struct mock_w5500 *m = (struct mock_w5500 *)ctx;
  CHECK(!m->cs_active);
  m->cs_active = 1;
  m->hdr_pos = 0u;
}

static void mock_cs_high(void *ctx) {
  struct mock_w5500 *m = (struct mock_w5500 *)ctx;
  CHECK(m->cs_active);
  CHECK(m->hdr_pos == 3u);
  m->cs_active = 0;
}

static void mock_handle_s0_cr(struct mock_w5500 *m, uint8_t cmd) {
  m->s0_cr = cmd;
  if (cmd == W5500_Sn_CR_OPEN) {
    if (!m->fail_open && (m->s0_mr & 0x0Fu) == W5500_Sn_MR_MACRAW) {
      m->s0_sr = W5500_Sn_SR_MACRAW;
      m->s0_tx_fsr = (uint16_t)((unsigned)m->txbuf_kb[0] * 1024u);
      m->s0_tx_rd = 0u;
      m->s0_tx_wr = 0u;
      m->s0_rx_rsr = 0u;
      m->s0_rx_rd = 0u;
      m->s0_rx_rd_committed = 0u;
      m->s0_rx_wr = 0u;
    }
  } else if (cmd == W5500_Sn_CR_SEND) {
    uint16_t len = (uint16_t)(m->s0_tx_wr - m->s0_tx_rd);
    uint16_t i;
    m->send_cmd_count++;
    if ((m->s0_ir & (W5500_Sn_IR_SEND_OK | W5500_Sn_IR_TIMEOUT)) != 0u) {
      m->saw_send_with_stale_ir = 1;
    }
    CHECK(len <= sizeof m->last_tx);
    for (i = 0u; i < len; i++) {
      m->last_tx[i] = m->tx_buf[(uint16_t)(m->s0_tx_rd + i) & 0x3FFFu];
    }
    m->last_tx_len = len;
    m->s0_tx_rd = m->s0_tx_wr;
    m->s0_tx_fsr = (uint16_t)(((unsigned)m->txbuf_kb[0] * 1024u) - len);
    m->tx_pending = 1;
    m->tx_delay_polls = m->send_ok_delay;
  } else if (cmd == W5500_Sn_CR_RECV) {
    uint16_t consumed = (uint16_t)(m->s0_rx_rd - m->s0_rx_rd_committed);
    uint16_t i;
    /* Poison consumed bytes immediately on RECV so any driver bug that reads
       payload bytes after committing Sn_RX_RD + RECV is caught. */
    for (i = 0u; i < consumed; i++) {
      m->rx_buf[(uint16_t)(m->s0_rx_rd_committed + i) & 0x3FFFu] = 0xCCu;
    }
    m->s0_rx_rd_committed = m->s0_rx_rd;
    m->s0_rx_rsr = (uint16_t)(m->s0_rx_wr - m->s0_rx_rd_committed);
    m->recv_cmd_count++;
  }
  if (!m->stick_cr && m->cr_clear_polls == 0) {
    m->s0_cr = 0u;
  }
}

static uint8_t mock_read_byte(struct mock_w5500 *m, uint8_t bsb, uint16_t addr) {
  if (bsb == W5500_BSB_COMMON) {
    if (addr == W5500_REG_MR) {
      uint8_t v = m->mr;
      if (!m->stick_mr_rst && m->mr_rst_polls > 0) {
        m->mr_rst_polls--;
        if (m->mr_rst_polls == 0) {
          m->mr = 0u;
        }
      }
      return v;
    }
    if (addr >= W5500_REG_SHAR && addr < W5500_REG_SHAR + 6u) {
      return m->shar[addr - W5500_REG_SHAR];
    }
    if (addr == W5500_REG_PHYCFGR) {
      return m->phycfgr;
    }
    if (addr == W5500_REG_VERSIONR) {
      return m->versionr;
    }
    return 0u;
  }

  if (bsb == W5500_BSB_S0_REG) {
    switch (addr) {
      case W5500_Sn_MR:
        return m->s0_mr;
      case W5500_Sn_CR: {
        uint8_t v = m->s0_cr;
        if (!m->stick_cr && m->cr_clear_polls > 0) {
          m->cr_clear_polls--;
          if (m->cr_clear_polls == 0) {
            m->s0_cr = 0u;
          }
        }
        return v;
      }
      case W5500_Sn_IR:
        if (m->tx_pending) {
          m->send_ok_polls_seen++;
          if (m->tx_delay_polls > 0) {
            m->tx_delay_polls--;
          } else if (!m->inject_tx_hang) {
            m->tx_pending = 0;
            m->s0_tx_fsr = (uint16_t)((unsigned)m->txbuf_kb[0] * 1024u);
            if (m->inject_tx_timeout) {
              m->s0_ir |= W5500_Sn_IR_TIMEOUT;
            } else {
              m->s0_ir |= W5500_Sn_IR_SEND_OK;
            }
          }
        }
        return m->s0_ir;
      case W5500_Sn_SR:
        return m->s0_sr;
      case W5500_Sn_RXBUF_SIZE:
        return m->rxbuf_kb[0];
      case W5500_Sn_TXBUF_SIZE:
        return m->txbuf_kb[0];
      case W5500_Sn_TX_FSR: {
        uint16_t v = m->s0_tx_fsr;
        if (m->fsr_tear_reads > 0) {
          v = 0x1234u;
        } else if (m->fsr_busy_reads > 0) {
          v = 8u;
        }
        return (uint8_t)(v >> 8);
      }
      case W5500_Sn_TX_FSR + 1u: {
        uint16_t v = m->s0_tx_fsr;
        if (m->fsr_tear_reads > 0) {
          m->fsr_tear_reads--;
          v = 0x1234u;
        } else if (m->fsr_busy_reads > 0) {
          m->fsr_busy_reads--;
          v = 8u;
        }
        return (uint8_t)(v & 0xFFu);
      }
      case W5500_Sn_TX_WR:
        return (uint8_t)(m->s0_tx_wr >> 8);
      case W5500_Sn_TX_WR + 1u:
        return (uint8_t)(m->s0_tx_wr & 0xFFu);
      case W5500_Sn_RX_RSR: {
        uint16_t v = (m->rsr_tear_reads > 0) ? 0x00FFu : m->s0_rx_rsr;
        return (uint8_t)(v >> 8);
      }
      case W5500_Sn_RX_RSR + 1u: {
        uint16_t v = m->s0_rx_rsr;
        if (m->rsr_tear_reads > 0) {
          m->rsr_tear_reads--;
          v = 0x00FFu;
        }
        return (uint8_t)(v & 0xFFu);
      }
      case W5500_Sn_RX_RD:
        return (uint8_t)(m->s0_rx_rd >> 8);
      case W5500_Sn_RX_RD + 1u:
        return (uint8_t)(m->s0_rx_rd & 0xFFu);
      default:
        return 0u;
    }
  }

  if (bsb == W5500_BSB_S0_TX) {
    CHECK(m->txbuf_kb[0] == 16u);
    return m->tx_buf[addr & 0x3FFFu];
  }

  if (bsb == W5500_BSB_S0_RX) {
    CHECK(m->rxbuf_kb[0] == 16u);
    return m->rx_buf[addr & 0x3FFFu];
  }

  if ((bsb & 0x03u) == 1u) {
    uint8_t sock = (uint8_t)(bsb >> 2);
    CHECK(sock < 8u);
    if (addr == W5500_Sn_RXBUF_SIZE) return m->rxbuf_kb[sock];
    if (addr == W5500_Sn_TXBUF_SIZE) return m->txbuf_kb[sock];
  }
  return 0u;
}

static void mock_write_byte(struct mock_w5500 *m, uint8_t bsb, uint16_t addr, uint8_t val) {
  if (bsb == W5500_BSB_COMMON) {
    if (addr == W5500_REG_MR && (val & W5500_MR_RST) != 0u) {
      mock_soft_reset(m);
      return;
    }
    if (addr >= W5500_REG_SHAR && addr < W5500_REG_SHAR + 6u) {
      m->shar[addr - W5500_REG_SHAR] = val;
      return;
    }
    return;
  }

  if ((bsb & 0x03u) == 1u) {
    uint8_t sock = (uint8_t)(bsb >> 2);
    CHECK(sock < 8u);
    if (addr == W5500_Sn_RXBUF_SIZE) {
      unsigned s;
      m->rxbuf_kb[sock] = val;
      s = sum8(m->rxbuf_kb);
      if (s > m->max_rx_kb_sum) {
        m->max_rx_kb_sum = s;
      }
      return;
    }
    if (addr == W5500_Sn_TXBUF_SIZE) {
      unsigned s;
      m->txbuf_kb[sock] = val;
      s = sum8(m->txbuf_kb);
      if (s > m->max_tx_kb_sum) {
        m->max_tx_kb_sum = s;
      }
      return;
    }
    if (sock == 0u) {
      switch (addr) {
        case W5500_Sn_MR:
          m->s0_mr = val;
          return;
        case W5500_Sn_CR:
          mock_handle_s0_cr(m, val);
          return;
        case W5500_Sn_IR:
          /* W5500 Sn_IR is write-1-to-clear. */
          m->s0_ir &= (uint8_t)~val;
          return;
        case W5500_Sn_TX_WR:
          m->s0_tx_wr = (uint16_t)(((uint16_t)val << 8) | (m->s0_tx_wr & 0xFFu));
          return;
        case W5500_Sn_TX_WR + 1u:
          m->s0_tx_wr = (uint16_t)((m->s0_tx_wr & 0xFF00u) | val);
          return;
        case W5500_Sn_RX_RD:
          m->s0_rx_rd = (uint16_t)(((uint16_t)val << 8) | (m->s0_rx_rd & 0xFFu));
          return;
        case W5500_Sn_RX_RD + 1u:
          m->s0_rx_rd = (uint16_t)((m->s0_rx_rd & 0xFF00u) | val);
          return;
        default:
          return;
      }
    }
    return;
  }

  if (bsb == W5500_BSB_S0_TX) {
    CHECK(m->txbuf_kb[0] == 16u);
    m->tx_buf[addr & 0x3FFFu] = val;
    return;
  }

  die("unexpected write BSB", __LINE__);
}

static void mock_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
  struct mock_w5500 *m = (struct mock_w5500 *)ctx;
  size_t i;
  CHECK(m->cs_active);
  for (i = 0u; i < len; i++) {
    uint8_t out = tx ? tx[i] : 0u;
    uint8_t in = 0xFFu;
    if (m->hdr_pos < 3u) {
      m->hdr[m->hdr_pos++] = out;
      in = 0u;
      if (m->hdr_pos == 3u) {
        CHECK((m->hdr[2] & 0x03u) == 0u); /* VDM mode OM=00 */
        m->cur_addr = w5500_be16(m->hdr);
        m->cur_bsb = (uint8_t)((m->hdr[2] >> 3) & 0x1Fu);
        m->cur_write = (m->hdr[2] >> 2) & 1;
      }
    } else {
      if (m->cur_write) {
        mock_write_byte(m, m->cur_bsb, m->cur_addr, out);
        in = 0u;
      } else {
        in = mock_read_byte(m, m->cur_bsb, m->cur_addr);
      }
      m->cur_addr++;
    }
    if (rx != NULL) {
      rx[i] = in;
    }
  }
}

static struct w5500_spi make_spi(struct mock_w5500 *m) {
  struct w5500_spi s;
  s.cs_low = mock_cs_low;
  s.cs_high = mock_cs_high;
  s.xfer = mock_xfer;
  s.ctx = m;
  s.cmd_wait_n = 64u;
  s.tx_wait_n = 64u;
  return s;
}

static void test_frame_helpers(void) {
  uint8_t hdr[3];
  struct w5500_rx_plan p;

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

  CHECK(w5500_ptr_add(0xFFFFu, 1u) == 0x0000u);
  CHECK(w5500_ptr_add(0xFFFEu, 10u) == 0x0008u);
  CHECK(!w5500_tx_len_ok(0u));
  CHECK(!w5500_tx_len_ok(13u));
  CHECK(w5500_tx_len_ok(14u));
  CHECK(w5500_tx_len_ok(1518u));
  CHECK(!w5500_tx_len_ok(1519u));

  p = w5500_rx_plan(0u, 0u, 1520u);
  CHECK(p.action == W5500_RX_EMPTY && p.advance == 0u);
  p = w5500_rx_plan(1u, 10u, 1520u);
  CHECK(p.action == W5500_RX_EMPTY && p.advance == 0u);
  p = w5500_rx_plan(64u, 0u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);
  p = w5500_rx_plan(64u, 1u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);
  p = w5500_rx_plan(64u, 65u, 1520u);
  CHECK(p.action == W5500_RX_FLUSH && p.advance == 64u);
  p = w5500_rx_plan(100u, 2u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 0u && p.advance == 2u);
  p = w5500_rx_plan(100u, 15u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 13u && p.advance == 15u);
  p = w5500_rx_plan(100u, 16u, 1520u);
  CHECK(p.action == W5500_RX_KEEP && p.frame_len == 14u && p.advance == 16u);
  p = w5500_rx_plan(1600u, 1522u, 1520u);
  CHECK(p.action == W5500_RX_KEEP && p.frame_len == 1520u && p.advance == 1522u);
  p = w5500_rx_plan(1600u, 1523u, 1520u);
  CHECK(p.action == W5500_RX_DROP && p.frame_len == 1521u && p.advance == 1523u);
}

static void test_init_and_link(void) {
  static const uint8_t mac[6] = {0x02u, 0x4Du, 0x55u, 0x52u, 0x4Fu, 0x01u};
  struct mock_w5500 m;
  struct w5500_spi spi = make_spi(&m);
  uint8_t ver = 0xAAu;
  size_t s;

  /* Wrong VERSIONR reports observed version and fails immediately. */
  mock_init_state(&m);
  m.versionr = 0xFFu;
  CHECK(w5500_core_init(&spi, mac, &ver) == W5500_ERR_VERSION);
  CHECK(ver == 0xFFu);

  /* Stuck MR.RST times out cleanly. */
  mock_init_state(&m);
  m.stick_mr_rst = 1;
  CHECK(w5500_core_init(&spi, mac, &ver) == W5500_ERR_RESET);
  CHECK(ver == W5500_VERSION_ID);

  /* OPEN failure when Sn_SR does not enter MACRAW. */
  mock_init_state(&m);
  m.fail_open = 1;
  CHECK(w5500_core_init(&spi, mac, &ver) == W5500_ERR_OPEN);

  /* Full init: delayed MR.RST clear, stale Sn_IR bits, buffer-order check. */
  mock_init_state(&m);
  m.mr_rst_polls = 3;
  m.cr_clear_polls = 2;
  m.inject_stale_ir_after_reset = 1;
  CHECK(w5500_core_init(&spi, mac, &ver) == W5500_OK);
  CHECK(ver == W5500_VERSION_ID);
  CHECK(memcmp(m.shar, mac, 6u) == 0);
  /* Total configured RX/TX SRAM must NEVER exceed 16 KiB at any step
     (Sockets 1-7 must be zeroed before Socket 0 is set to 16 KiB). */
  CHECK(m.max_rx_kb_sum <= 16u);
  CHECK(m.max_tx_kb_sum <= 16u);
  CHECK(m.rxbuf_kb[0] == 16u && m.txbuf_kb[0] == 16u);
  for (s = 1u; s < 8u; s++) {
    CHECK(m.rxbuf_kb[s] == 0u && m.txbuf_kb[s] == 0u);
  }
  CHECK(m.s0_mr == (W5500_Sn_MR_MFEN | W5500_Sn_MR_MACRAW));
  CHECK(m.s0_sr == W5500_Sn_SR_MACRAW);
  CHECK(m.s0_ir == 0u);

  /* Link status reads PHYCFGR.LNK (bit 0). */
  m.phycfgr = 0xBAu;
  CHECK(w5500_core_link_up(&spi) == 0);
  m.phycfgr = 0xBBu;
  CHECK(w5500_core_link_up(&spi) == 1);
}

static void test_tx_path(void) {
  static const uint8_t mac[6] = {0x02u, 0x4Du, 0x55u, 0x52u, 0x4Fu, 0x01u};
  struct mock_w5500 m;
  struct w5500_spi spi = make_spi(&m);
  uint8_t frame[96];
  struct w5500_chunk chunks[4];
  size_t i;

  mock_init_state(&m);
  CHECK(w5500_core_init(&spi, mac, NULL) == W5500_OK);

  for (i = 0u; i < sizeof frame; i++) {
    frame[i] = (uint8_t)(0x30u + i);
  }
  chunks[0].data = frame;
  chunks[0].len = 20u;
  chunks[1].data = NULL;
  chunks[1].len = 0u; /* empty chunk skipped cleanly */
  chunks[2].data = frame + 20u;
  chunks[2].len = 44u;
  chunks[3].data = frame + 64u;
  chunks[3].len = 32u;

  /* Reject invalid lengths before touching the chip. */
  CHECK(w5500_core_send(&spi, chunks, 4u, 0u) == W5500_ERR_ARG);
  CHECK(w5500_core_send(&spi, chunks, 4u, 13u) == W5500_ERR_ARG);
  CHECK(w5500_core_send(&spi, chunks, 4u, 1519u) == W5500_ERR_ARG);
  CHECK(m.send_cmd_count == 0u);

  /* Multi-chunk TX across 0xFFFF -> 0x0000 wraparound with:
     - stale SEND_OK pre-set (must be cleared before SEND)
     - torn Sn_TX_FSR read + temporary low FSR polls
     - delayed Sn_IR.SEND_OK completion (must wait and then clear Sn_IR). */
  m.s0_tx_rd = 0xFFE0u;
  m.s0_tx_wr = 0xFFE0u;
  m.s0_ir = W5500_Sn_IR_SEND_OK;
  m.fsr_tear_reads = 1;
  m.fsr_busy_reads = 2;
  m.send_ok_delay = 4;
  CHECK(w5500_core_send(&spi, chunks, 4u, sizeof frame) == W5500_OK);
  CHECK(m.send_cmd_count == 1u);
  CHECK(!m.saw_send_with_stale_ir);
  CHECK(m.send_ok_polls_seen >= 5u);
  CHECK(m.s0_ir == 0u);
  CHECK(m.s0_tx_wr == 0x0040u);
  CHECK(m.last_tx_len == sizeof frame);
  CHECK(memcmp(m.last_tx, frame, sizeof frame) == 0);

  /* Back-to-back second send works cleanly without losing frames. */
  {
    uint8_t frame2[64];
    struct w5500_chunk c2;
    for (i = 0u; i < sizeof frame2; i++) {
      frame2[i] = (uint8_t)(0xA0u + i);
    }
    c2.data = frame2;
    c2.len = (uint16_t)sizeof frame2;
    m.send_ok_delay = 2;
    CHECK(w5500_core_send(&spi, &c2, 1u, sizeof frame2) == W5500_OK);
    CHECK(m.send_cmd_count == 2u);
    CHECK(!m.saw_send_with_stale_ir);
    CHECK(m.s0_ir == 0u);
    CHECK(m.last_tx_len == sizeof frame2);
    CHECK(memcmp(m.last_tx, frame2, sizeof frame2) == 0);
  }

  /* TX TIMEOUT returns W5500_ERR_SEND and clears Sn_IR.TIMEOUT. */
  m.inject_tx_timeout = 1;
  m.send_ok_delay = 1;
  CHECK(w5500_core_send(&spi, chunks, 4u, sizeof frame) == W5500_ERR_SEND);
  CHECK(m.s0_ir == 0u);
  m.inject_tx_timeout = 0;

  /* Missing SEND_OK (hang) returns W5500_ERR_SEND after tx_wait_n polls. */
  m.inject_tx_hang = 1;
  CHECK(w5500_core_send(&spi, chunks, 4u, sizeof frame) == W5500_ERR_SEND);
  m.inject_tx_hang = 0;
  m.tx_pending = 0;
  m.s0_tx_fsr = 16384u;

  /* Insufficient Sn_TX_FSR returns W5500_ERR_SPACE. */
  m.s0_tx_fsr = 32u;
  CHECK(w5500_core_send(&spi, chunks, 4u, sizeof frame) == W5500_ERR_SPACE);
}

static void test_rx_path(void) {
  static const uint8_t mac[6] = {0x02u, 0x4Du, 0x55u, 0x52u, 0x4Fu, 0x01u};
  struct mock_w5500 m;
  struct w5500_spi spi = make_spi(&m);
  uint8_t f1[60], f_short[8], f_big[1522], f2[128], got[1520];
  struct w5500_rx_plan plan;
  uint16_t rd = 0u;
  uint16_t saved_rsr;
  size_t i;

  mock_init_state(&m);
  CHECK(w5500_core_init(&spi, mac, NULL) == W5500_OK);

  /* Place RX ring 36 bytes before 16-bit wraparound (0xFFFF -> 0x0000). */
  m.s0_rx_wr = 0xFFDCu;
  m.s0_rx_rd = 0xFFDCu;
  m.s0_rx_rd_committed = 0xFFDCu;

  for (i = 0u; i < sizeof f1; i++) f1[i] = (uint8_t)(0x10u + i);
  for (i = 0u; i < sizeof f_short; i++) f_short[i] = 0xAAu;
  for (i = 0u; i < sizeof f_big; i++) f_big[i] = (uint8_t)(i & 0xFFu);
  for (i = 0u; i < sizeof f2; i++) f2[i] = (uint8_t)(0x80u + i);

  mock_rx_push_macraw(&m, f1, (uint16_t)sizeof f1);          /* wraps 0xFFFF -> 0x001A */
  mock_rx_push_macraw(&m, f_short, (uint16_t)sizeof f_short); /* < 14 -> DROP */
  mock_rx_push_macraw(&m, f_big, (uint16_t)sizeof f_big);     /* > 1520 -> DROP */
  mock_rx_push_macraw(&m, f2, (uint16_t)sizeof f2);

  /* OOM deferral: peek with a torn Sn_RX_RSR read must stabilize, return KEEP,
     and leave Sn_RX_RD and Sn_RX_RSR completely untouched when caller skips
     commit (simulating pbuf_alloc() == NULL). */
  saved_rsr = m.s0_rx_rsr;
  m.rsr_tear_reads = 1;
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_KEEP);
  CHECK(plan.frame_len == sizeof f1);
  CHECK(plan.advance == sizeof f1 + 2u);
  CHECK(rd == 0xFFDCu);
  CHECK(m.s0_rx_rd == 0xFFDCu);
  CHECK(m.s0_rx_rsr == saved_rsr);
  CHECK(m.recv_cmd_count == 0u);

  /* Retry peek after OOM: frame is still intact at the same pointer. */
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_KEEP && plan.frame_len == sizeof f1 && rd == 0xFFDCu);

  /* Read payload in two chunks (simulating chained pbufs) starting at rd + 2
     BEFORE committing Sn_RX_RD + RECV (commit poisons consumed bytes to 0xCC). */
  memset(got, 0, sizeof got);
  w5500_core_rx_read(&spi, w5500_ptr_add(rd, 2u), got, 20u);
  w5500_core_rx_read(&spi, w5500_ptr_add(rd, 22u), got + 20u, 40u);
  CHECK(w5500_core_rx_commit(&spi, rd, plan.advance) == W5500_OK);
  CHECK(memcmp(got, f1, sizeof f1) == 0);
  CHECK(m.s0_rx_rd == 0x001Au);
  CHECK(m.recv_cmd_count == 1u);
  CHECK((m.s0_ir & W5500_Sn_IR_RECV) == 0u);

  /* Short frame: DROP + commit advances cleanly past it. */
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_DROP && plan.advance == sizeof f_short + 2u);
  CHECK(w5500_core_rx_commit(&spi, rd, plan.advance) == W5500_OK);

  /* Oversized frame: DROP + commit advances cleanly past it. */
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_DROP && plan.advance == sizeof f_big + 2u);
  CHECK(w5500_core_rx_commit(&spi, rd, plan.advance) == W5500_OK);

  /* Final frame f2: KEEP, read at rd + 2, commit, exact match. */
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_KEEP && plan.frame_len == sizeof f2);
  w5500_core_rx_read(&spi, w5500_ptr_add(rd, 2u), got, plan.frame_len);
  CHECK(w5500_core_rx_commit(&spi, rd, plan.advance) == W5500_OK);
  CHECK(memcmp(got, f2, sizeof f2) == 0);

  /* Ring is now empty and Sn_IR.RECV is clear. */
  plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
  CHECK(plan.action == W5500_RX_EMPTY);
  CHECK(m.s0_rx_rsr == 0u && m.s0_rx_rd == m.s0_rx_wr);
  CHECK(m.s0_ir == 0u);

  /* Corrupt header recovery: FLUSH advances by full rsr and clears Sn_IR. */
  {
    uint8_t bad[6] = {0x12u, 0x34u, 0xDEu, 0xADu, 0xBEu, 0xEFu};
    mock_rx_push_bytes(&m, bad, sizeof bad);
    plan = w5500_core_rx_peek(&spi, sizeof got, &rd);
    CHECK(plan.action == W5500_RX_FLUSH && plan.advance == sizeof bad);
    CHECK(w5500_core_rx_commit(&spi, rd, plan.advance) == W5500_OK);
    CHECK(m.s0_rx_rsr == 0u && m.s0_ir == 0u);
  }

  /* Stuck Sn_CR on commit returns W5500_ERR_CMD. */
  m.stick_cr = 1;
  CHECK(w5500_core_rx_commit(&spi, m.s0_rx_rd, 0u) == W5500_ERR_CMD);
}

#define MOCK_SEG_SIZE 512u
#define MOCK_MAX_SEGS 4u
#define MOCK_MAX_DELIVERED 8u

struct mock_rx_buf {
  uint8_t segs[MOCK_MAX_SEGS][MOCK_SEG_SIZE];
  uint16_t seg_len[MOCK_MAX_SEGS];
  size_t nsegs;
  uint16_t tot_len;
  int in_use;
};

struct mock_rx_pool {
  struct mock_rx_buf slots[MOCK_MAX_DELIVERED];
  size_t free_segs;
  uint8_t delivered[MOCK_MAX_DELIVERED][1520];
  uint16_t delivered_len[MOCK_MAX_DELIVERED];
  size_t delivered_n;
  unsigned alloc_fails;
  unsigned freed_n;
  unsigned drop_bad;
  unsigned drop_oom;
  unsigned drop_commit;
};

static void *pool_alloc(void *ctx, uint16_t len) {
  struct mock_rx_pool *p = (struct mock_rx_pool *)ctx;
  size_t need = ((size_t)len + MOCK_SEG_SIZE - 1u) / MOCK_SEG_SIZE;
  size_t i;
  uint16_t rem;

  if (need == 0u || need > MOCK_MAX_SEGS || need > p->free_segs) {
    p->alloc_fails++;
    return NULL;
  }
  for (i = 0u; i < MOCK_MAX_DELIVERED; i++) {
    if (!p->slots[i].in_use) {
      size_t s;
      p->slots[i].in_use = 1;
      p->slots[i].nsegs = need;
      p->slots[i].tot_len = len;
      rem = len;
      for (s = 0u; s < need; s++) {
        uint16_t take = (rem > MOCK_SEG_SIZE) ? MOCK_SEG_SIZE : rem;
        p->slots[i].seg_len[s] = take;
        rem = (uint16_t)(rem - take);
      }
      p->free_segs -= need;
      return &p->slots[i];
    }
  }
  p->alloc_fails++;
  return NULL;
}

static void *pool_next_seg(void *ctx, void *buf, void *iter,
                           uint8_t **data_out, uint16_t *len_out) {
  struct mock_rx_buf *b = (struct mock_rx_buf *)buf;
  size_t idx = (iter == NULL) ? 0u : ((size_t)((uint16_t *)iter - b->seg_len) + 1u);
  (void)ctx;
  if (idx >= b->nsegs) {
    return NULL;
  }
  *data_out = b->segs[idx];
  *len_out = b->seg_len[idx];
  return &b->seg_len[idx];
}

static void pool_free(void *ctx, void *buf) {
  struct mock_rx_pool *p = (struct mock_rx_pool *)ctx;
  struct mock_rx_buf *b = (struct mock_rx_buf *)buf;
  CHECK(b->in_use);
  b->in_use = 0;
  p->free_segs += b->nsegs;
  p->freed_n++;
}

static void pool_deliver(void *ctx, void *buf) {
  struct mock_rx_pool *p = (struct mock_rx_pool *)ctx;
  struct mock_rx_buf *b = (struct mock_rx_buf *)buf;
  size_t s;
  size_t off = 0u;
  CHECK(p->delivered_n < MOCK_MAX_DELIVERED);
  for (s = 0u; s < b->nsegs; s++) {
    memcpy(p->delivered[p->delivered_n] + off, b->segs[s], b->seg_len[s]);
    off += b->seg_len[s];
  }
  CHECK(off == b->tot_len);
  p->delivered_len[p->delivered_n] = b->tot_len;
  p->delivered_n++;
  pool_free(ctx, buf);
}

static void pool_drop(void *ctx, int reason) {
  struct mock_rx_pool *p = (struct mock_rx_pool *)ctx;
  if (reason == W5500_DROP_BAD) {
    p->drop_bad++;
  } else if (reason == W5500_DROP_OOM) {
    p->drop_oom++;
  } else if (reason == W5500_DROP_COMMIT) {
    p->drop_commit++;
  } else {
    die("unexpected drop reason", __LINE__);
  }
}

static struct w5500_rx_ops make_rx_ops(struct mock_rx_pool *p) {
  struct w5500_rx_ops ops;
  ops.alloc = pool_alloc;
  ops.next_seg = pool_next_seg;
  ops.deliver = pool_deliver;
  ops.free_buf = pool_free;
  ops.drop = pool_drop;
  ops.ctx = p;
  return ops;
}

static void test_rx_poll(void) {
  static const uint8_t mac[6] = {0x02u, 0x4Du, 0x55u, 0x52u, 0x4Fu, 0x01u};
  struct mock_w5500 m;
  struct w5500_spi spi = make_spi(&m);
  struct mock_rx_pool pool;
  struct w5500_rx_ops ops = make_rx_ops(&pool);
  struct w5500_rx_state st;
  uint8_t f1[60], f_short[8], f_big[1522], f_mtu[1500], f3[64], f4[64];
  size_t i;

  mock_init_state(&m);
  CHECK(w5500_core_init(&spi, mac, NULL) == W5500_OK);
  memset(&pool, 0, sizeof pool);
  pool.free_segs = 8u;
  st.oom_streak = 0u;

  for (i = 0u; i < sizeof f1; i++) f1[i] = (uint8_t)(0x11u + i);
  for (i = 0u; i < sizeof f_short; i++) f_short[i] = 0xAAu;
  for (i = 0u; i < sizeof f_big; i++) f_big[i] = (uint8_t)(i & 0xFFu);
  for (i = 0u; i < sizeof f_mtu; i++) f_mtu[i] = (uint8_t)((i * 7u) ^ 0x5Au);
  for (i = 0u; i < sizeof f3; i++) f3[i] = (uint8_t)(0x40u + i);
  for (i = 0u; i < sizeof f4; i++) f4[i] = (uint8_t)(0x90u + i);

  /* 1. Multi-segment chained read across 0xFFFF -> 0x0000 wraparound + budget cap. */
  m.s0_rx_wr = 0xFFDCu;
  m.s0_rx_rd = 0xFFDCu;
  m.s0_rx_rd_committed = 0xFFDCu;

  mock_rx_push_macraw(&m, f1, (uint16_t)sizeof f1);
  mock_rx_push_macraw(&m, f_short, (uint16_t)sizeof f_short);
  mock_rx_push_macraw(&m, f_big, (uint16_t)sizeof f_big);
  mock_rx_push_macraw(&m, f_mtu, (uint16_t)sizeof f_mtu); /* 3 x 512 B segments */
  mock_rx_push_macraw(&m, f3, (uint16_t)sizeof f3);
  mock_rx_push_macraw(&m, f4, (uint16_t)sizeof f4);

  /* Budget = 4 stops after f1, f_short, f_big, f_mtu; f3 and f4 stay queued. */
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 4u, 4u) == W5500_OK);
  CHECK(pool.delivered_n == 2u);
  CHECK(pool.drop_bad == 2u && pool.drop_oom == 0u && pool.drop_commit == 0u);
  CHECK(pool.delivered_len[0] == sizeof f1 &&
        memcmp(pool.delivered[0], f1, sizeof f1) == 0);
  CHECK(pool.delivered_len[1] == sizeof f_mtu &&
        memcmp(pool.delivered[1], f_mtu, sizeof f_mtu) == 0);
  CHECK(m.s0_rx_rsr == (sizeof f3 + 2u) + (sizeof f4 + 2u));

  /* Second poll drains f3 and f4 and leaves the ring empty. */
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 4u, 4u) == W5500_OK);
  CHECK(pool.delivered_n == 4u);
  CHECK(pool.delivered_len[2] == sizeof f3 &&
        memcmp(pool.delivered[2], f3, sizeof f3) == 0);
  CHECK(pool.delivered_len[3] == sizeof f4 &&
        memcmp(pool.delivered[3], f4, sizeof f4) == 0);
  CHECK(m.s0_rx_rsr == 0u && m.s0_ir == 0u);
  CHECK(pool.free_segs == 8u);

  /* 2. Head-of-line OOM deadlock breaker:
     Pool has 1 free 512 B segment. A 1500 B frame (needs 3 segments) sits ahead
     of a 60 B TCP ACK (needs 1 segment). Polls 1..3 defer without consuming the
     head frame; poll 4 drops it (W5500_DROP_OOM) and delivers the ACK behind it. */
  memset(&pool, 0, sizeof pool);
  pool.free_segs = 1u;
  st.oom_streak = 0u;
  mock_rx_push_macraw(&m, f_mtu, (uint16_t)sizeof f_mtu);
  mock_rx_push_macraw(&m, f1, (uint16_t)sizeof f1);
  {
    uint16_t rd_before = m.s0_rx_rd;
    uint16_t rsr_before = m.s0_rx_rsr;
    unsigned k;
    for (k = 1u; k <= 3u; k++) {
      CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
      CHECK(st.oom_streak == k);
      CHECK(pool.delivered_n == 0u && pool.drop_oom == 0u);
      CHECK(m.s0_rx_rd == rd_before && m.s0_rx_rsr == rsr_before);
    }
    CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
    CHECK(st.oom_streak == 0u);
    CHECK(pool.drop_oom == 1u);
    CHECK(pool.delivered_n == 1u);
    CHECK(pool.delivered_len[0] == sizeof f1 &&
          memcmp(pool.delivered[0], f1, sizeof f1) == 0);
    CHECK(m.s0_rx_rsr == 0u && m.s0_ir == 0u);
  }

  /* 3. Transient OOM recovery: streak resets once pool buffers return. */
  memset(&pool, 0, sizeof pool);
  pool.free_segs = 1u;
  st.oom_streak = 0u;
  mock_rx_push_macraw(&m, f_mtu, (uint16_t)sizeof f_mtu);
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
  CHECK(st.oom_streak == 2u && pool.drop_oom == 0u);
  pool.free_segs = 4u;
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
  CHECK(st.oom_streak == 0u && pool.drop_oom == 0u && pool.delivered_n == 1u);
  CHECK(pool.delivered_len[0] == sizeof f_mtu &&
        memcmp(pool.delivered[0], f_mtu, sizeof f_mtu) == 0);

  /* 4. Corrupt header flush through w5500_core_rx_poll(). */
  {
    uint8_t bad[6] = {0x12u, 0x34u, 0xDEu, 0xADu, 0xBEu, 0xEFu};
    memset(&pool, 0, sizeof pool);
    pool.free_segs = 8u;
    mock_rx_push_bytes(&m, bad, sizeof bad);
    CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_OK);
    CHECK(pool.drop_bad == 1u && m.s0_rx_rsr == 0u && m.s0_ir == 0u);
  }

  /* 5. Commit error returns W5500_ERR_CMD, reports W5500_DROP_COMMIT, and frees buf. */
  memset(&pool, 0, sizeof pool);
  pool.free_segs = 8u;
  mock_rx_push_macraw(&m, f3, (uint16_t)sizeof f3);
  m.stick_cr = 1;
  CHECK(w5500_core_rx_poll(&spi, &ops, &st, 1520u, 8u, 4u) == W5500_ERR_CMD);
  CHECK(pool.drop_commit == 1u && pool.delivered_n == 0u && pool.freed_n == 1u);
  CHECK(pool.free_segs == 8u);
}

int main(void) {
  test_frame_helpers();
  test_init_and_link();
  test_tx_path();
  test_rx_path();
  test_rx_poll();
  printf("PASS w5500\n");
  return 0;
}
