#ifndef GLUE_WS_H
#define GLUE_WS_H

#include <stdint.h>

/* Per-connection WebSocket engine. The receive bytes live in the
   slot buffer. msg is the reassembly buffer (MURO_WS_MAX_MESSAGE).
   Nothing here allocates.

   After the upgrade the idle deadline is WS_IDLE_MS with no protocol
   progress. It sends Close 1001 and then uses the same peer-close
   wait as a protocol error (WS_CLOSE_WAIT_MS). A peer TCP close
   while the socket is still open ends the connection with no Close
   frame. */

#define WS_ST_OPEN 1
#define WS_ST_WAIT 2
#define WS_ST_DEAD 3

#define WS_IDLE_MS 30000u
#define WS_CLOSE_WAIT_MS 2000u

struct ws_eng {
  uint8_t state;
  uint8_t frag;
  uint8_t utf8;
  uint8_t mop;
  uint16_t mlen;
  uint16_t done;
  uint16_t rpos;
  uint16_t want;
  uint16_t span;
  uint8_t sending;
  uint8_t pay_in_buf;
  uint8_t close_tcp;
  uint8_t enter_wait;
  uint8_t peer_closed;
  uint8_t skip_all;
  uint32_t skip;
  uint8_t hdr[14];
  uint8_t hdr_len;
  uint8_t hdr_off;
  const uint8_t *pay;
  uint16_t pay_len;
  uint16_t pay_off;
  uint8_t close_body[2];
  uint32_t idle_lo;
  uint32_t idle_hi;
  uint32_t wait_lo;
  uint32_t wait_hi;
};

/* 0: not a WebSocket upgrade. The HTTP handler answers it.
   1: dyn holds a 101 response of *dyn_len bytes and a NUL.
   2: the book refused the upgrade. *status is 400 or 426.
   Neither 1 nor 2 calls hand. */
int ws_consider(const uint8_t *req, uint32_t req_n, uint8_t *scratch,
                uint32_t scratch_cap, char *dyn, uint32_t dyn_cap,
                uint16_t *dyn_len, uint32_t *status);

void ws_open(struct ws_eng *w, uint32_t now_lo, uint32_t now_hi);

/* Payload bytes arrived. Restarts the idle deadline while open. */
void ws_touch(struct ws_eng *w, uint32_t now_lo, uint32_t now_hi);

/* 1: a frame was queued or consumed, call again. 0: need more bytes
   or a later tick. -1: close TCP now. */
int ws_step(struct ws_eng *w, uint8_t *buf, uint16_t *filled, uint8_t *msg,
            uint32_t now_lo, uint32_t now_hi, int eof);

/* tcp_write has accepted every byte of the current outbound frame. */
void ws_queued(struct ws_eng *w, uint8_t *buf, uint16_t *filled,
               uint32_t now_lo, uint32_t now_hi);

#endif
