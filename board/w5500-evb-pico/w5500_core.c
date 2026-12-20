#include "w5500_core.h"

#include <stddef.h>
#include <stdint.h>

static void w5500_write_buf(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb,
                            const uint8_t *buf, size_t len) {
  uint8_t hdr[3];
  w5500_spi_hdr(addr, bsb, 1, hdr);
  spi->cs_low(spi->ctx);
  spi->xfer(spi->ctx, hdr, NULL, sizeof hdr);
  if (len > 0u) {
    spi->xfer(spi->ctx, buf, NULL, len);
  }
  spi->cs_high(spi->ctx);
}

static void w5500_read_buf(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb,
                           uint8_t *buf, size_t len) {
  uint8_t hdr[3];
  w5500_spi_hdr(addr, bsb, 0, hdr);
  spi->cs_low(spi->ctx);
  spi->xfer(spi->ctx, hdr, NULL, sizeof hdr);
  if (len > 0u) {
    spi->xfer(spi->ctx, NULL, buf, len);
  }
  spi->cs_high(spi->ctx);
}

static uint8_t w5500_rd8(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb) {
  uint8_t v = 0u;
  w5500_read_buf(spi, addr, bsb, &v, 1u);
  return v;
}

static void w5500_wr8(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb, uint8_t v) {
  w5500_write_buf(spi, addr, bsb, &v, 1u);
}

static uint16_t w5500_rd16(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb) {
  uint8_t b[2];
  w5500_read_buf(spi, addr, bsb, b, 2u);
  return w5500_be16(b);
}

/* W5500 datasheet requires reading dynamic 16-bit size counters (Sn_TX_FSR,
   Sn_RX_RSR) until two consecutive reads agree to avoid mid-update tearing. */
static uint16_t w5500_rd16_stable(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb) {
  uint16_t a = w5500_rd16(spi, addr, bsb);
  uint32_t i;
  for (i = 0u; i < 8u; i++) {
    uint16_t b = w5500_rd16(spi, addr, bsb);
    if (a == b) {
      return b;
    }
    a = b;
  }
  return a;
}

static void w5500_wr16(const struct w5500_spi *spi, uint16_t addr, uint8_t bsb, uint16_t v) {
  uint8_t b[2];
  b[0] = (uint8_t)(v >> 8);
  b[1] = (uint8_t)(v & 0xFFu);
  w5500_write_buf(spi, addr, bsb, b, 2u);
}

static int w5500_cmd(const struct w5500_spi *spi, uint8_t cmd) {
  uint32_t i;
  w5500_wr8(spi, W5500_Sn_CR, W5500_BSB_S0_REG, cmd);
  for (i = 0u; i < spi->cmd_wait_n; i++) {
    if (w5500_rd8(spi, W5500_Sn_CR, W5500_BSB_S0_REG) == 0u) {
      return W5500_OK;
    }
  }
  return W5500_ERR_CMD;
}

int w5500_core_init(const struct w5500_spi *spi, const uint8_t mac[6], uint8_t *ver_out) {
  uint8_t ver;
  uint32_t i;
  uint8_t s;

  ver = w5500_rd8(spi, W5500_REG_VERSIONR, W5500_BSB_COMMON);
  if (ver_out != NULL) {
    *ver_out = ver;
  }
  if (ver != W5500_VERSION_ID) {
    return W5500_ERR_VERSION;
  }

  /* Software reset and wait for MR.RST to self-clear. */
  w5500_wr8(spi, W5500_REG_MR, W5500_BSB_COMMON, W5500_MR_RST);
  for (i = 0u; i < spi->cmd_wait_n; i++) {
    if ((w5500_rd8(spi, W5500_REG_MR, W5500_BSB_COMMON) & W5500_MR_RST) == 0u) {
      break;
    }
  }
  if (i >= spi->cmd_wait_n) {
    return W5500_ERR_RESET;
  }

  /* Program MAC into SHAR for hardware MAC filtering (MFEN). */
  w5500_write_buf(spi, W5500_REG_SHAR, W5500_BSB_COMMON, mac, 6u);

  /* Zero Sockets 1-7 first so total configured RX/TX SRAM never exceeds 16 KiB,
     then assign all 16 KiB RX and 16 KiB TX to Socket 0. */
  for (s = 1u; s < 8u; s++) {
    uint8_t bsb = W5500_BSB_Sn_REG(s);
    w5500_wr8(spi, W5500_Sn_RXBUF_SIZE, bsb, 0u);
    w5500_wr8(spi, W5500_Sn_TXBUF_SIZE, bsb, 0u);
  }
  w5500_wr8(spi, W5500_Sn_RXBUF_SIZE, W5500_BSB_S0_REG, 16u);
  w5500_wr8(spi, W5500_Sn_TXBUF_SIZE, W5500_BSB_S0_REG, 16u);

  /* Open Socket 0 in MACRAW mode with MAC filter enabled (accept own MAC + broadcast). */
  w5500_wr8(spi, W5500_Sn_MR, W5500_BSB_S0_REG, W5500_Sn_MR_MFEN | W5500_Sn_MR_MACRAW);
  if (w5500_cmd(spi, W5500_Sn_CR_OPEN) != W5500_OK) {
    return W5500_ERR_OPEN;
  }
  if (w5500_rd8(spi, W5500_Sn_SR, W5500_BSB_S0_REG) != W5500_Sn_SR_MACRAW) {
    return W5500_ERR_OPEN;
  }

  /* Clear any latched Socket 0 interrupt bits so INTn stays deasserted. */
  w5500_wr8(spi, W5500_Sn_IR, W5500_BSB_S0_REG, W5500_Sn_IR_ALL);
  return W5500_OK;
}

int w5500_core_link_up(const struct w5500_spi *spi) {
  return (w5500_rd8(spi, W5500_REG_PHYCFGR, W5500_BSB_COMMON) & W5500_PHY_LNK) != 0u;
}

int w5500_core_send(const struct w5500_spi *spi, const struct w5500_chunk *chunks,
                    size_t nchunks, uint32_t tot_len) {
  uint32_t i;
  uint16_t wr;
  size_t c;

  if (!w5500_tx_len_ok(tot_len)) {
    return W5500_ERR_ARG;
  }

  for (i = 0u; i < spi->tx_wait_n; i++) {
    uint16_t fsr = w5500_rd16_stable(spi, W5500_Sn_TX_FSR, W5500_BSB_S0_REG);
    if ((uint32_t)fsr >= tot_len) {
      break;
    }
  }
  if (i >= spi->tx_wait_n) {
    return W5500_ERR_SPACE;
  }

  wr = w5500_rd16(spi, W5500_Sn_TX_WR, W5500_BSB_S0_REG);
  for (c = 0u; c < nchunks; c++) {
    if (chunks[c].len > 0u) {
      w5500_write_buf(spi, wr, W5500_BSB_S0_TX, chunks[c].data, chunks[c].len);
      wr = w5500_ptr_add(wr, chunks[c].len);
    }
  }
  w5500_wr16(spi, W5500_Sn_TX_WR, W5500_BSB_S0_REG, wr);

  /* Clear stale TX completion bits, trigger SEND, then wait for SEND_OK
     and clear it so back-to-back TCP segments never collide and INTn clears. */
  w5500_wr8(spi, W5500_Sn_IR, W5500_BSB_S0_REG, W5500_Sn_IR_SEND_OK | W5500_Sn_IR_TIMEOUT);
  if (w5500_cmd(spi, W5500_Sn_CR_SEND) != W5500_OK) {
    return W5500_ERR_CMD;
  }
  for (i = 0u; i < spi->tx_wait_n; i++) {
    uint8_t ir = w5500_rd8(spi, W5500_Sn_IR, W5500_BSB_S0_REG);
    if ((ir & W5500_Sn_IR_SEND_OK) != 0u) {
      w5500_wr8(spi, W5500_Sn_IR, W5500_BSB_S0_REG, W5500_Sn_IR_SEND_OK);
      return W5500_OK;
    }
    if ((ir & W5500_Sn_IR_TIMEOUT) != 0u) {
      w5500_wr8(spi, W5500_Sn_IR, W5500_BSB_S0_REG, W5500_Sn_IR_TIMEOUT);
      return W5500_ERR_SEND;
    }
  }
  return W5500_ERR_SEND;
}

struct w5500_rx_plan w5500_core_rx_peek(const struct w5500_spi *spi, uint16_t cap,
                                        uint16_t *rd_out) {
  uint16_t rsr = w5500_rd16_stable(spi, W5500_Sn_RX_RSR, W5500_BSB_S0_REG);
  uint16_t rd;
  uint8_t hdr[2];
  uint16_t raw_len;

  if (rsr < 2u) {
    if (rd_out != NULL) {
      *rd_out = 0u;
    }
    return w5500_rx_plan(rsr, 0u, cap);
  }
  rd = w5500_rd16(spi, W5500_Sn_RX_RD, W5500_BSB_S0_REG);
  if (rd_out != NULL) {
    *rd_out = rd;
  }
  w5500_read_buf(spi, rd, W5500_BSB_S0_RX, hdr, 2u);
  raw_len = w5500_be16(hdr);
  return w5500_rx_plan(rsr, raw_len, cap);
}

void w5500_core_rx_read(const struct w5500_spi *spi, uint16_t addr, uint8_t *dst, size_t len) {
  if (len > 0u) {
    w5500_read_buf(spi, addr, W5500_BSB_S0_RX, dst, len);
  }
}

int w5500_core_rx_commit(const struct w5500_spi *spi, uint16_t rd, uint16_t advance) {
  int rc;
  w5500_wr16(spi, W5500_Sn_RX_RD, W5500_BSB_S0_REG, w5500_ptr_add(rd, advance));
  rc = w5500_cmd(spi, W5500_Sn_CR_RECV);
  w5500_wr8(spi, W5500_Sn_IR, W5500_BSB_S0_REG, W5500_Sn_IR_RECV);
  return rc;
}

int w5500_core_rx_poll(const struct w5500_spi *spi, const struct w5500_rx_ops *ops,
                       struct w5500_rx_state *state, uint16_t cap, uint32_t budget,
                       uint8_t oom_drop_after) {
  uint32_t n;

  for (n = 0u; n < budget; n++) {
    uint16_t rd = 0u;
    struct w5500_rx_plan plan = w5500_core_rx_peek(spi, cap, &rd);
    void *buf;
    void *iter;
    uint16_t off;
    uint16_t rem;

    if (plan.action == W5500_RX_EMPTY) {
      state->oom_streak = 0u;
      return W5500_OK;
    }

    if (plan.action != W5500_RX_KEEP) {
      state->oom_streak = 0u;
      if (ops->drop != NULL) {
        ops->drop(ops->ctx, W5500_DROP_BAD);
      }
      if (w5500_core_rx_commit(spi, rd, plan.advance) != W5500_OK) {
        if (ops->drop != NULL) {
          ops->drop(ops->ctx, W5500_DROP_COMMIT);
        }
        return W5500_ERR_CMD;
      }
      continue;
    }

    buf = ops->alloc(ops->ctx, plan.frame_len);
    if (buf == NULL) {
      /* Defer the head frame briefly so lwIP can reclaim pool buffers, but
         drop it after oom_drop_after consecutive failed polls so TCP ACKs
         queued behind an unallocatable full-size frame cannot deadlock. */
      if (oom_drop_after > 0u) {
        state->oom_streak++;
        if (state->oom_streak >= oom_drop_after) {
          state->oom_streak = 0u;
          if (ops->drop != NULL) {
            ops->drop(ops->ctx, W5500_DROP_OOM);
          }
          if (w5500_core_rx_commit(spi, rd, plan.advance) != W5500_OK) {
            if (ops->drop != NULL) {
              ops->drop(ops->ctx, W5500_DROP_COMMIT);
            }
            return W5500_ERR_CMD;
          }
          continue;
        }
      }
      return W5500_OK;
    }

    state->oom_streak = 0u;
    off = w5500_ptr_add(rd, 2u);
    rem = plan.frame_len;
    iter = NULL;
    while (rem > 0u) {
      uint8_t *seg_data = NULL;
      uint16_t seg_len = 0u;
      iter = ops->next_seg(ops->ctx, buf, iter, &seg_data, &seg_len);
      if (iter == NULL) {
        break;
      }
      if (seg_len > rem) {
        seg_len = rem;
      }
      if (seg_len > 0u) {
        w5500_core_rx_read(spi, off, seg_data, seg_len);
        off = w5500_ptr_add(off, seg_len);
        rem = (uint16_t)(rem - seg_len);
      }
    }

    if (rem != 0u) {
      if (ops->drop != NULL) {
        ops->drop(ops->ctx, W5500_DROP_BAD);
      }
      ops->free_buf(ops->ctx, buf);
      return W5500_ERR_ARG;
    }

    if (w5500_core_rx_commit(spi, rd, plan.advance) != W5500_OK) {
      if (ops->drop != NULL) {
        ops->drop(ops->ctx, W5500_DROP_COMMIT);
      }
      ops->free_buf(ops->ctx, buf);
      return W5500_ERR_CMD;
    }
    ops->deliver(ops->ctx, buf);
  }
  return W5500_OK;
}
