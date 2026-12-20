#ifndef BOARD_W5500_EVB_PICO_W5500_CORE_H
#define BOARD_W5500_EVB_PICO_W5500_CORE_H

#include "w5500_frame.h"

#include <stddef.h>
#include <stdint.h>

/* Portable W5500 Socket-0 MACRAW protocol driver over injectable SPI ops.
   Shared directly by board/w5500-evb-pico/w5500.c (RP2040 hardware) and
   scripts/test-w5500.c (host byte-level W5500 SPI emulator). */

struct w5500_spi {
  void (*cs_low)(void *ctx);
  void (*cs_high)(void *ctx);
  void (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
  void *ctx;
  uint32_t cmd_wait_n; /* Bounded poll count for Sn_CR / MR.RST clear */
  uint32_t tx_wait_n;  /* Bounded poll count for Sn_TX_FSR and Sn_IR.SEND_OK */
};

struct w5500_chunk {
  const uint8_t *data;
  uint16_t len;
};

#define W5500_OK           0
#define W5500_ERR_VERSION -1
#define W5500_ERR_RESET   -2
#define W5500_ERR_OPEN    -3
#define W5500_ERR_ARG     -4
#define W5500_ERR_SPACE   -5
#define W5500_ERR_SEND    -6
#define W5500_ERR_CMD     -7

#define W5500_DROP_BAD    1 /* Short, oversized, or corrupt MACRAW frame */
#define W5500_DROP_OOM    2 /* Head frame dropped after consecutive alloc failures */
#define W5500_DROP_COMMIT 3 /* Sn_CR = RECV failed to clear */

/* Receive buffer callbacks for w5500_core_rx_poll(). Keeping the allocate,
   segmented read, commit, and OOM-drop loop in w5500_core.c lets host tests
   exercise the exact hardware receive path without lwIP dependencies. */
struct w5500_rx_ops {
  void *(*alloc)(void *ctx, uint16_t len);
  /* Walk segments of buf: pass iter == NULL for the first segment, then pass
     the previously returned cursor. Returns NULL when no segments remain. */
  void *(*next_seg)(void *ctx, void *buf, void *iter, uint8_t **data_out, uint16_t *len_out);
  void (*deliver)(void *ctx, void *buf);
  void (*free_buf)(void *ctx, void *buf);
  void (*drop)(void *ctx, int reason);
  void *ctx;
};

struct w5500_rx_state {
  uint8_t oom_streak;
};

/* Verify VERSIONR == 0x04, soft-reset, program MAC into SHAR, zero Sockets 1-7
   buffers BEFORE allocating 16 KiB RX/TX to Socket 0, open Socket 0 in
   MACRAW + MFEN mode, and clear Sn_IR. Writes the observed VERSIONR byte to
   *ver_out (when non-NULL) for bringup diagnostics. */
int w5500_core_init(const struct w5500_spi *spi, const uint8_t mac[6], uint8_t *ver_out);

/* Return 1 if PHYCFGR.LNK is set (link up), 0 otherwise. */
int w5500_core_link_up(const struct w5500_spi *spi);

/* Transmit one Ethernet frame assembled from chunks[0..nchunks).
   Waits for Sn_TX_FSR >= tot_len, writes payload at Sn_TX_WR, clears
   SEND_OK/TIMEOUT in Sn_IR, issues SEND, waits for Sn_IR.SEND_OK, and clears
   Sn_IR.SEND_OK before returning. */
int w5500_core_send(const struct w5500_spi *spi, const struct w5500_chunk *chunks,
                    size_t nchunks, uint32_t tot_len);

/* Inspect the head of Socket 0's RX ring WITHOUT advancing Sn_RX_RD or issuing
   RECV. */
struct w5500_rx_plan w5500_core_rx_peek(const struct w5500_spi *spi, uint16_t cap,
                                        uint16_t *rd_out);

/* Read len bytes from Socket 0's RX ring at 16-bit offset addr. */
void w5500_core_rx_read(const struct w5500_spi *spi, uint16_t addr, uint8_t *dst, size_t len);

/* Advance Sn_RX_RD by advance bytes, issue RECV, and clear Sn_IR.RECV. */
int w5500_core_rx_commit(const struct w5500_spi *spi, uint16_t rd, uint16_t advance);

/* Poll up to budget frames from Socket 0's RX ring:
   - Allocates a receive buffer via ops->alloc BEFORE reading payload or
     committing Sn_RX_RD + RECV.
   - If allocation fails, defers the head frame in W5500 SRAM until
     oom_drop_after consecutive failed polls, then drops it so smaller packets
     (such as TCP ACKs that free pool buffers) behind it cannot deadlock.
   - Checks every w5500_core_rx_commit() return code and stops on error. */
int w5500_core_rx_poll(const struct w5500_spi *spi, const struct w5500_rx_ops *ops,
                       struct w5500_rx_state *state, uint16_t cap, uint32_t budget,
                       uint8_t oom_drop_after);

#endif
