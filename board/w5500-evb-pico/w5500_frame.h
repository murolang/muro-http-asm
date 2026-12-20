#ifndef BOARD_W5500_EVB_PICO_W5500_FRAME_H
#define BOARD_W5500_EVB_PICO_W5500_FRAME_H

#include <stdint.h>

/* Pure W5500 register/framing helpers for MACRAW mode on Socket 0.
   No hardware or lwIP dependencies, so host unit tests (scripts/test-w5500.c)
   exercise this exact code. */

/* W5500 SPI Block Select Bits (BSB[4:0]) */
#define W5500_BSB_COMMON  0x00u
#define W5500_BSB_S0_REG  0x01u
#define W5500_BSB_S0_TX   0x02u
#define W5500_BSB_S0_RX   0x03u
#define W5500_BSB_Sn_REG(n) ((uint8_t)(((n) * 4u) + 1u))

/* Common Register offsets (BSB = 0x00) */
#define W5500_REG_MR       0x0000u
#define W5500_REG_SHAR     0x0009u /* 6-byte Source Hardware Address (MAC) */
#define W5500_REG_PHYCFGR  0x002Eu
#define W5500_REG_VERSIONR 0x0039u

#define W5500_MR_RST       0x80u
#define W5500_PHY_LNK      0x01u /* Bit 0: 1 = link up, 0 = link down */
#define W5500_VERSION_ID   0x04u

/* Socket Register offsets (BSB = Sn_REG) */
#define W5500_Sn_MR         0x0000u
#define W5500_Sn_CR         0x0001u
#define W5500_Sn_IR         0x0002u
#define W5500_Sn_SR         0x0003u
#define W5500_Sn_RXBUF_SIZE 0x001Eu
#define W5500_Sn_TXBUF_SIZE 0x001Fu
#define W5500_Sn_TX_FSR     0x0020u /* 2-byte BE TX Free Size */
#define W5500_Sn_TX_WR      0x0024u /* 2-byte BE TX Write Pointer */
#define W5500_Sn_RX_RSR     0x0026u /* 2-byte BE RX Received Size */
#define W5500_Sn_RX_RD      0x0028u /* 2-byte BE RX Read Pointer */

/* Socket Mode / Command / Interrupt / Status values for MACRAW */
#define W5500_Sn_MR_MACRAW   0x04u
#define W5500_Sn_MR_MFEN     0x80u /* MAC filter: accept own MAC + broadcast */
#define W5500_Sn_CR_OPEN     0x01u
#define W5500_Sn_CR_CLOSE    0x10u
#define W5500_Sn_CR_SEND     0x20u
#define W5500_Sn_CR_RECV     0x40u
#define W5500_Sn_IR_RECV     0x04u
#define W5500_Sn_IR_TIMEOUT  0x08u
#define W5500_Sn_IR_SEND_OK  0x10u
#define W5500_Sn_IR_ALL      0x1Fu
#define W5500_Sn_SR_MACRAW   0x42u

#define W5500_RX_EMPTY 0
#define W5500_RX_KEEP  1
#define W5500_RX_DROP  2
#define W5500_RX_FLUSH 3

struct w5500_rx_plan {
  uint16_t frame_len; /* Ethernet payload length excluding 2-byte MACRAW header */
  uint16_t advance;   /* Bytes to advance Sn_RX_RD before issuing RECV */
  int action;         /* W5500_RX_EMPTY / KEEP / DROP / FLUSH */
};

/* Build the 8-bit W5500 SPI control byte for VDM (Variable Data Length Mode, OM=00).
   Bit [7:3] = BSB, Bit [2] = RWB (1=write, 0=read), Bit [1:0] = 00 (VDM). */
static inline uint8_t w5500_ctrl_byte(uint8_t bsb, int is_write) {
  return (uint8_t)(((bsb & 0x1Fu) << 3) | (is_write ? 0x04u : 0x00u));
}

/* Fill the 3-byte SPI address + control header. */
static inline void w5500_spi_hdr(uint16_t addr, uint8_t bsb, int is_write, uint8_t hdr[3]) {
  hdr[0] = (uint8_t)(addr >> 8);
  hdr[1] = (uint8_t)(addr & 0xFFu);
  hdr[2] = w5500_ctrl_byte(bsb, is_write);
}

static inline uint16_t w5500_be16(const uint8_t b[2]) {
  return (uint16_t)(((uint16_t)b[0] << 8) | (uint16_t)b[1]);
}

static inline uint16_t w5500_ptr_add(uint16_t ptr, uint16_t delta) {
  return (uint16_t)(ptr + delta);
}

static inline int w5500_tx_len_ok(uint32_t len) {
  return len >= 14u && len <= 1518u;
}

/* Plan how to consume one MACRAW frame from Socket 0's RX ring.
   In W5500 MACRAW mode, every stored packet begins with a 2-byte big-endian
   length (raw_len) that INCLUDES the 2-byte header itself (W5500 strips the
   4-byte Ethernet FCS).
   - rsr < 2: ring empty (or partial header not yet committed).
   - raw_len < 2 or raw_len > rsr: corrupt/desynced length -> flush all rsr bytes.
   - frame_len < 14 or frame_len > cap: drop frame while still advancing by raw_len.
   - otherwise: read frame_len bytes starting at rd + 2, advance rd by raw_len. */
static inline struct w5500_rx_plan w5500_rx_plan(uint16_t rsr, uint16_t raw_len, uint16_t cap) {
  struct w5500_rx_plan plan;
  plan.frame_len = 0u;
  plan.advance = 0u;
  plan.action = W5500_RX_EMPTY;
  if (rsr < 2u) {
    return plan;
  }
  if (raw_len < 2u || raw_len > rsr) {
    plan.advance = rsr;
    plan.action = W5500_RX_FLUSH;
    return plan;
  }
  plan.frame_len = (uint16_t)(raw_len - 2u);
  plan.advance = raw_len;
  if (plan.frame_len < 14u || plan.frame_len > cap) {
    plan.action = W5500_RX_DROP;
    return plan;
  }
  plan.action = W5500_RX_KEEP;
  return plan;
}

#endif
