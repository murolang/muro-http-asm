#include "board.h"
#include "muro_limits.h"
#include "ws.h"

#include "lwip/init.h"
#include "lwip/sys.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Glue for the emitted HTTP/1.1 step (step.stepFact) and response
   renderer (render.s).
   One fact is one call. The step book chooses 400, 413, 414, 417, 431,
   and 501 for a method or transfer coding it does not implement,
   plus keep-alive and any pipelined tail.
   This file routes a book-accepted request: 200 for GET /, 404 for
   any other GET, 501 for a known method other than GET, and reports
   that choice through hand. HTTP/1.1 response bytes are rendered into
   render_buf by the emitted render book (httpRender, httpMalformed,
   httpInternal, httpNotImplemented, httpTooLarge, httpExpect,
   httpContinue) and copied into the slot's dyn buffer for draining.
   Span 1 (statusNow) is a protocol status written here, then the
   connection closes with no wrote fact: the book is already phase 2.
   Span 2 is the handler write or an owed protocol status (phase 1).
   Span 6 is the 100 Continue interim.
   A wrote fact is reported once, when tcp_write has accepted every
   byte of the span. St.left is still 0 and n equals the owed length,
   so the book finishes that span in the same call and classifies the
   tail from the buffer argument. Waiting for the peer to ack would
   stall a pipelined tail that is already in the buffer.
   The book arms wake as now + IDLE_MS when dl is 0. This file sends
   fact now only when that wake is due and no span is outstanding.
   max is MURO_BODY_LIMIT, so 413 is the book's decision. */

/* BUF_N is MURO_HEADER_LIMIT + MURO_BODY_LIMIT from core/muro_limits.h,
   the same pair scripts/emit.sh writes into the books. Four
   connections keep 32768 bytes of receive buffers. A fifth is
   aborted in accept_cb. */
#define N_CONN 4
#define FUSE 24
/* Autobahn 6.2.3 coalesces 32 one-octet fragments (~64 steps) into one TCP
   segment; capped at 128 steps over <= TCP_WND (1072 B), <5 ms at 25 MHz. */
#define WS_FUSE 128
/* Sliding idle budget. The split-request test is well under this. */
#define IDLE_MS 30000u

#define FACT_ACCEPTED 1u
#define FACT_BYTES 2u
#define FACT_PEER 3u
#define FACT_WROTE 4u
#define FACT_FAIL 5u
#define FACT_NOW 6u

/* Out is 15 U64 words. Field i is words 2i (lo) and 2i+1 (hi). */
#define O_PHASE 0
#define O_CODE 2
#define O_CLOSE 4
#define O_STATUS 6
#define O_SPAN 12
#define O_COVER 14
#define O_LEFT 16
#define O_WAKE 18
#define O_KEEP 20
#define O_HEND 22
#define O_TE 24
#define O_SAW 26
#define O_CL 28

/* St is 8 U64 words, same lo/hi layout, in slot.st. */
#define S_PHASE 0
#define S_CODE 2
#define S_LEFT 4
#define S_KEEP 6
#define S_HEND 8
#define S_TE 10
#define S_SAW 12
#define S_CL 14

extern void muro_call_step_fact(const uint32_t *st, const uint32_t *nums,
                                const uint8_t *buf, uint32_t n, uint32_t *out);
extern void muro_call_hand(const uint32_t *in, uint32_t *out);
extern void muro_path_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern void muro_method_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern uint64_t framedEndAt(uint64_t hend, uint64_t te, uint64_t sawCL, uint64_t cl,
                            const uint8_t *p, uint32_t n);
extern void httpMalformed(void);
extern void httpInternal(void);
extern void httpNotImplemented(void);
extern void httpTooLarge(void);
extern void httpExpect(void);
extern void httpContinue(void);
extern void muro_call_render_date(uint8_t *buf, uint32_t cap,
                                  const uint8_t *date, uint32_t date_n,
                                  void (*fn)(void), uint32_t *out);
extern void muro_call_http_render(uint8_t *buf, uint32_t cap,
                                  const uint32_t *args, uint32_t *out);

/* No RTC on this board. Use the same epoch IMF-fixdate muro-http uses
   when the host clock is unavailable. */
static const char HTTP_DATE[] = "Thu, 01 Jan 1970 00:00:00 GMT";
static const char TEXT_PLAIN[] = "Content-Type: text/plain; charset=utf-8\r\n";

struct slot {
  uint32_t st[16];
  uint8_t buf[BUF_N];
  struct tcp_pcb *pcb;
  const char *resp;
  uint32_t wake_lo;
  uint32_t wake_hi;
  uint16_t filled;
  uint16_t offered;
  uint16_t resp_off;
  uint16_t resp_len;
  uint8_t offered_eof;
  uint8_t eof;
  uint8_t used;
  uint8_t in_pump;
  uint8_t close_after;
  /* ws_arm: the 101 is still draining. ws_mode: the step book is done. */
  uint8_t ws_arm;
  uint8_t ws_mode;
  struct pbuf *held;
  uint16_t held_off;
  char dyn[192];
  struct ws_eng ws;
  uint8_t msg[MURO_WS_MAX_MESSAGE];
};

static struct slot slots[N_CONN] __attribute__((aligned(8)));
/* Shared with the trampolines. The books do not call back into lwIP,
   and in_pump keeps pump from re-entering, so one copy is enough.
   render_buf holds the monotonic cursor for core/render.s (at most 210
   bytes for httpCode, 248 for httpCL, plus the status line, date, and
   final joined response). The returned slice is copied into slot.dyn. */
static uint32_t step_out[30] __attribute__((aligned(8)));
static uint32_t nums[14] __attribute__((aligned(8)));
static uint32_t hand_in[26] __attribute__((aligned(8)));
static uint8_t render_buf[768] __attribute__((aligned(8)));
static uint32_t render_args[14] __attribute__((aligned(8)));

static uint32_t u_lo(uint32_t idx) { return step_out[idx]; }

static int u_is(uint32_t idx, uint32_t v) {
  return step_out[idx] == v && step_out[idx + 1] == 0u;
}

static void copy_u64(uint32_t *dst, uint32_t src) {
  dst[0] = step_out[src];
  dst[1] = step_out[src + 1];
}

static uint64_t st_u64(const struct slot *s, uint32_t idx) {
  return (uint64_t)s->st[idx] | ((uint64_t)s->st[idx + 1] << 32);
}

static void remember(struct slot *s) {
  copy_u64(&s->st[S_PHASE], O_PHASE);
  copy_u64(&s->st[S_CODE], O_CODE);
  copy_u64(&s->st[S_LEFT], O_LEFT);
  copy_u64(&s->st[S_KEEP], O_KEEP);
  copy_u64(&s->st[S_HEND], O_HEND);
  copy_u64(&s->st[S_TE], O_TE);
  copy_u64(&s->st[S_SAW], O_SAW);
  copy_u64(&s->st[S_CL], O_CL);
  s->wake_lo = step_out[O_WAKE];
  s->wake_hi = step_out[O_WAKE + 1];
}

/* sys_now is a 32-bit millisecond counter that wraps after about 49.7
   days. The book takes now and returns wake as U64, so this extends the
   counter to 64 bits. The main loop and every step call it far more often
   than once per wrap, so a smaller reading always means one wrap. */
static uint32_t clock_lo;
static uint32_t clock_hi;

static uint64_t now_ms(void) {
  uint32_t lo = sys_now();
  if (lo < clock_lo) {
    clock_hi++;
  }
  clock_lo = lo;
  return ((uint64_t)clock_hi << 32) | lo;
}

static void call_fact(struct slot *s, uint32_t fact, uint32_t n, uint32_t owed) {
  memset(nums, 0, sizeof nums);
  nums[0] = fact;
  nums[2] = MURO_BODY_LIMIT;
  nums[4] = n;
  nums[6] = owed;
  {
    uint64_t now = now_ms();
    nums[8] = (uint32_t)now;
    nums[9] = (uint32_t)(now >> 32);
  }
  nums[12] = IDLE_MS;
  muro_call_step_fact(s->st, nums, s->buf, s->filled, step_out);
}

static int slice_is(const uint32_t *span, const char *lit) {
  const uint8_t *p = (const uint8_t *)(uintptr_t)span[0];
  uint32_t n = span[1];
  uint32_t i = 0;
  while (lit[i] != 0) {
    if (i >= n || p[i] != (uint8_t)lit[i]) {
      return 0;
    }
    i++;
  }
  return i == n;
}

static void close_slot(struct slot *s) {
  struct tcp_pcb *pcb = s->pcb;
  if (s->held != NULL) {
    pbuf_free(s->held);
    s->held = NULL;
  }
  s->pcb = NULL;
  s->used = 0;
  s->resp = NULL;
  s->close_after = 0;
  s->ws_arm = 0;
  s->ws_mode = 0;
  if (pcb == NULL) {
    return;
  }
  tcp_arg(pcb, NULL);
  tcp_recv(pcb, NULL);
  tcp_sent(pcb, NULL);
  tcp_err(pcb, NULL);
  tcp_poll(pcb, NULL, 0);
  if (tcp_close(pcb) != ERR_OK) {
    tcp_abort(pcb);
  }
}

static void start_bytes(struct slot *s, const uint8_t *p, uint32_t n,
                        int close_after, uint32_t status) {
  if (n == 0u || n > sizeof s->dyn) {
    close_slot(s);
    return;
  }
  if ((const char *)p != s->dyn) {
    memcpy(s->dyn, p, n);
  }
  s->resp = s->dyn;
  s->resp_len = (uint16_t)n;
  s->resp_off = 0;
  s->close_after = close_after ? 1u : 0u;
  uart_puts("rsp ");
  uart_u32(status);
  uart_puts("\n");
}

static void start_date_resp(struct slot *s, void (*fn)(void),
                            int close_after, uint32_t status) {
  uint32_t span[2];
  muro_call_render_date(render_buf, (uint32_t)sizeof render_buf,
                        (const uint8_t *)HTTP_DATE,
                        (uint32_t)(sizeof HTTP_DATE - 1u), fn, span);
  start_bytes(s, (const uint8_t *)(uintptr_t)span[0], span[1], close_after, status);
}

static void start_rendered(struct slot *s, uint32_t status, const char *reason,
                           const char *extra, const char *body,
                           uint32_t keep, int close_after) {
  uint32_t span[2];
  memset(render_args, 0, sizeof render_args);
  render_args[0] = status;
  render_args[2] = (uint32_t)(uintptr_t)reason;
  render_args[3] = (uint32_t)strlen(reason);
  render_args[4] = (uint32_t)(uintptr_t)HTTP_DATE;
  render_args[5] = (uint32_t)(sizeof HTTP_DATE - 1u);
  render_args[6] = (uint32_t)(uintptr_t)extra;
  render_args[7] = (uint32_t)strlen(extra);
  render_args[8] = (uint32_t)(uintptr_t)body;
  render_args[9] = (uint32_t)strlen(body);
  render_args[10] = keep;
  muro_call_http_render(render_buf, (uint32_t)sizeof render_buf, render_args, span);
  start_bytes(s, (const uint8_t *)(uintptr_t)span[0], span[1], close_after, status);
}

static void start_status(struct slot *s, uint32_t code, int close_after) {
  if (code == 413u) {
    start_date_resp(s, httpTooLarge, close_after, 413u);
  } else if (code == 414u) {
    start_rendered(s, 414u, "URI Too Long", TEXT_PLAIN, "uri too long", 1u, close_after);
  } else if (code == 417u) {
    start_date_resp(s, httpExpect, close_after, 417u);
  } else if (code == 431u) {
    start_rendered(s, 431u, "Request Header Fields Too Large", TEXT_PLAIN,
                   "header fields", 1u, close_after);
  } else if (code == 500u) {
    start_date_resp(s, httpInternal, close_after, 500u);
  } else if (code == 501u) {
    start_date_resp(s, httpNotImplemented, close_after, 501u);
  } else {
    start_date_resp(s, httpMalformed, close_after, 400u);
  }
}

/* Drop the request the book just finished. end is framedEndAt of the
   pre-call framing facts. The book's own finishWrite sliced that same
   prefix, so the new hend is relative to the tail. */
static void compact(struct slot *s, uint64_t end) {
  uint32_t n;
  if (end == 0u || end > s->filled) {
    return;
  }
  n = (uint32_t)end;
  if (n < s->filled) {
    memmove(s->buf, s->buf + n, (size_t)(s->filled - n));
  }
  s->filled = (uint16_t)(s->filled - n);
  s->offered = 0xffffu;
  s->offered_eof = 0;
}

/* 1 when this request is a WebSocket upgrade attempt. 101 is queued
   and the step book is left behind once that response has drained.
   400 and 426 use the ordinary close-after path. Anything else,
   including GET /ws with no Upgrade, falls through to hand. */
static int try_upgrade(struct slot *s, uint32_t n) {
  uint32_t span[2];
  uint32_t status = 0;
  uint16_t dyn_len = 0;
  int kind;
  muro_path_view(s->buf, n, span);
  if (!slice_is(span, "/ws")) {
    return 0;
  }
  kind = ws_consider(s->buf, n, s->msg, MURO_WS_MAX_MESSAGE, s->dyn, (uint32_t)sizeof s->dyn,
                     &dyn_len, &status);
  if (kind == 0) {
    return 0;
  }
  if (kind == 1) {
    start_bytes(s, (const uint8_t *)s->dyn, dyn_len, 0, 101u);
    s->ws_arm = 1;
    return 1;
  }
  if (status == 426u) {
    start_rendered(s, 426u, "Upgrade Required", "Sec-WebSocket-Version: 13\r\n", "", 1u, 1);
  } else {
    start_date_resp(s, httpMalformed, 1, 400u);
  }
  return 1;
}

static void choose_and_hand(struct slot *s) {
  uint32_t span[2];
  uint32_t n = s->st[S_HEND];
  int status;
  int bad;
  if (s->st[S_HEND + 1] != 0u || n == 0u || n > s->filled) {
    n = s->filled;
  }
  if (try_upgrade(s, n)) {
    return;
  }
  muro_method_view(s->buf, n, span);
  if (!slice_is(span, "GET")) {
    status = 501;
  } else {
    muro_path_view(s->buf, n, span);
    status = slice_is(span, "/") ? 200 : 404;
  }
  bad = status >= 400;
  memset(hand_in, 0, sizeof hand_in);
  hand_in[0] = s->st[S_KEEP];
  hand_in[1] = s->st[S_KEEP + 1];
  hand_in[4] = bad ? 1u : 0u;
  hand_in[16] = 1u;
  hand_in[18] = s->st[S_HEND];
  hand_in[19] = s->st[S_HEND + 1];
  hand_in[20] = s->st[S_TE];
  hand_in[21] = s->st[S_TE + 1];
  hand_in[22] = s->st[S_SAW];
  hand_in[23] = s->st[S_SAW + 1];
  hand_in[24] = s->st[S_CL];
  hand_in[25] = s->st[S_CL + 1];
  muro_call_hand(hand_in, step_out);
  remember(s);
  if (status == 200) {
    start_rendered(s, 200u, "OK", "", "hello", s->st[S_KEEP] == 0u ? 0u : 1u, 0);
  } else if (status == 404) {
    start_rendered(s, 404u, "Not Found", "", "", 1u, 0);
  } else {
    start_date_resp(s, httpNotImplemented, 0, 501u);
  }
}

static void apply_fresh(struct slot *s, int finishing, uint32_t prev_keep, uint64_t fin_end,
                        int from_wrote) {
  uint32_t phase;
  uint32_t code;
  uint32_t span;
  int status_now;
  int cover;
  if (!s->used) {
    return;
  }
  if (finishing && prev_keep == 0u) {
    compact(s, fin_end);
  }
  phase = u_lo(O_PHASE);
  code = u_lo(O_CODE);
  span = u_lo(O_SPAN);
  status_now = u_is(O_STATUS, 1u);
  cover = u_is(O_COVER, 1u);
  remember(s);
  if (cover) {
    close_slot(s);
    return;
  }
  if (u_is(O_SPAN, 6u)) {
    start_date_resp(s, httpContinue, 0, 100u);
    return;
  }
  if (status_now) {
    start_status(s, code, 1);
    return;
  }
  if (phase == 0u || phase == 4u || phase == 7u) {
    s->resp = NULL;
    s->close_after = 0;
  } else if (phase == 2u) {
    close_slot(s);
    return;
  } else if (phase == 5u) {
    if (code == 500u) {
      start_date_resp(s, httpInternal, 1, 500u);
    } else {
      close_slot(s);
    }
    return;
  } else if (span == 2u && phase == 3u && code == 0u) {
    choose_and_hand(s);
  } else if (span == 2u && phase == 1u) {
    start_status(s, code, 0);
  } else if (span == 2u && phase == 3u && code == 500u) {
    start_date_resp(s, httpInternal, 0, 500u);
  } else if (u_is(O_CLOSE, 1u)) {
    close_slot(s);
    return;
  }
  /* A wrote already classified buf[0, filled). Do not feed those
     bytes again. eof is a separate fact, so leave it untold. */
  if (from_wrote && s->used && s->resp == NULL) {
    s->offered = s->filled;
    s->offered_eof = 0;
  }
}

static int reading_phase(uint32_t phase) {
  return phase == 0u || phase == 4u || phase == 7u;
}

static int wake_due(const struct slot *s) {
  if (s->wake_lo == 0u && s->wake_hi == 0u) {
    return 0;
  }
  return now_ms() >= (((uint64_t)s->wake_hi << 32) | s->wake_lo);
}

/* 1 when the span is fully queued, 0 when the send buffer is full,
   -1 on a hard error. */
static int drain(struct slot *s) {
  while (s->resp_off < s->resp_len) {
    uint16_t left = (uint16_t)(s->resp_len - s->resp_off);
    uint16_t space = tcp_sndbuf(s->pcb);
    uint16_t chunk = left < space ? left : space;
    u8_t flags;
    err_t err;
    if (chunk == 0u) {
      return 0;
    }
    flags = TCP_WRITE_FLAG_COPY;
    if ((uint16_t)(s->resp_off + chunk) < s->resp_len) {
      flags = (u8_t)(flags | TCP_WRITE_FLAG_MORE);
    }
    err = tcp_write(s->pcb, s->resp + s->resp_off, chunk, flags);
    if (err == ERR_MEM) {
      return 0;
    }
    if (err != ERR_OK) {
      return -1;
    }
    s->resp_off = (uint16_t)(s->resp_off + chunk);
    err = tcp_output(s->pcb);
    if (err != ERR_OK && err != ERR_MEM) {
      /* The copy is queued. Poll and tcp_sent call tcp_output again. */
    }
  }
  return 1;
}

static void report_wrote(struct slot *s) {
  uint32_t prev_phase = s->st[S_PHASE];
  uint32_t prev_keep = s->st[S_KEEP];
  uint32_t n = s->resp_len;
  uint32_t owed = s->resp_len;
  uint32_t left = s->st[S_LEFT];
  uint32_t base = left == 0u ? owed : left;
  int finishing = 0;
  uint64_t fin_end = 0;
  if ((prev_phase == 1u || prev_phase == 3u) && s->st[S_PHASE + 1] == 0u &&
      s->st[S_LEFT + 1] == 0u && n >= base) {
    finishing = 1;
    if (prev_keep == 0u && s->st[S_KEEP + 1] == 0u) {
      fin_end = framedEndAt(st_u64(s, S_HEND), st_u64(s, S_TE), st_u64(s, S_SAW),
                            st_u64(s, S_CL), s->buf, s->filled);
    }
  }
  s->resp = NULL;
  s->resp_off = 0;
  s->resp_len = 0;
  s->close_after = 0;
  call_fact(s, FACT_WROTE, n, owed);
  apply_fresh(s, finishing, prev_keep, fin_end, 1);
}

static void enter_ws(struct slot *s) {
  uint64_t end = framedEndAt(st_u64(s, S_HEND), st_u64(s, S_TE), st_u64(s, S_SAW), st_u64(s, S_CL),
                            s->buf, s->filled);
  uint64_t now;
  if (end == 0u || end > s->filled) {
    end = s->st[S_HEND];
    if (s->st[S_HEND + 1] != 0u || end > s->filled) {
      end = s->filled;
    }
  }
  compact(s, end);
  now = now_ms();
  ws_open(&s->ws, (uint32_t)now, (uint32_t)(now >> 32));
  s->ws_mode = 1;
}

/* Copy only what the engine still wants. A rejected payload is
   acknowledged and not stored. A pbuf that does not fit stays held.
   Returns 1 if any held byte was consumed, 0 otherwise. */
static int absorb_ws(struct slot *s) {
  int copied = 0;
  int moved = 0;
  while (s->held != NULL && s->held_off < s->held->tot_len) {
    uint16_t left = (uint16_t)(s->held->tot_len - s->held_off);
    uint16_t take;
    if (s->ws.skip_all) {
      take = left;
    } else if (s->ws.skip > 0u) {
      take = left;
      if ((uint32_t)take > s->ws.skip) {
        take = (uint16_t)s->ws.skip;
      }
      s->ws.skip -= take;
    } else {
      uint16_t space = (uint16_t)(BUF_N - s->filled);
      uint16_t want = s->ws.want;
      if (want == 0u || space == 0u) {
        break;
      }
      take = left;
      if (take > space) {
        take = space;
      }
      if (take > want) {
        take = want;
      }
      pbuf_copy_partial(s->held, s->buf + s->filled, take, s->held_off);
      s->filled = (uint16_t)(s->filled + take);
      s->ws.want = (uint16_t)(s->ws.want - take);
      copied = 1;
    }
    moved = 1;
    s->held_off = (uint16_t)(s->held_off + take);
    tcp_recved(s->pcb, take);
    if (s->held_off >= s->held->tot_len) {
      pbuf_free(s->held);
      s->held = NULL;
      s->held_off = 0;
    }
  }
  if (copied) {
    uint64_t now = now_ms();
    ws_touch(&s->ws, (uint32_t)now, (uint32_t)(now >> 32));
  }
  return moved;
}

/* 1 when the current frame is fully queued, 0 on backpressure, -1
   on a hard error. Bytes stay in order. A short write resumes from
   hdr_off or pay_off on the next tcp_sent.

   tcp_write copies into a PBUF_RAM from the 512-byte mem pool. The
   pbuf and the transport header take about 72 bytes, so one copy
   stays at or below 400. TCP_OVERSIZE is 0, so a write does not
   reserve a further tail. Nagle is off, so the short copies still
   leave promptly. */
#define WS_WRITE_CHUNK 400u
static int drain_ws(struct slot *s) {
  struct ws_eng *w = &s->ws;
  while (w->hdr_off < w->hdr_len || w->pay_off < w->pay_len) {
    const uint8_t *p;
    uint16_t left;
    uint16_t space = tcp_sndbuf(s->pcb);
    uint16_t chunk;
    err_t err;
    int from_hdr;
    if (space == 0u) {
      return 0;
    }
    if (w->hdr_off < w->hdr_len) {
      from_hdr = 1;
      p = w->hdr + w->hdr_off;
      left = (uint16_t)(w->hdr_len - w->hdr_off);
    } else {
      from_hdr = 0;
      p = w->pay + w->pay_off;
      left = (uint16_t)(w->pay_len - w->pay_off);
    }
    chunk = left < space ? left : space;
    if (chunk > WS_WRITE_CHUNK) {
      chunk = WS_WRITE_CHUNK;
    }
    err = tcp_write(s->pcb, p, chunk, TCP_WRITE_FLAG_COPY);
    if (err == ERR_MEM) {
      return 0;
    }
    if (err != ERR_OK) {
      return -1;
    }
    if (from_hdr) {
      w->hdr_off = (uint8_t)(w->hdr_off + chunk);
    } else {
      w->pay_off = (uint16_t)(w->pay_off + chunk);
    }
  }
  {
    err_t out_err = tcp_output(s->pcb);
    if (out_err != ERR_OK && out_err != ERR_MEM) {
      return -1;
    }
  }
  return 1;
}

static void ws_service(struct slot *s) {
  int i;
  for (i = 0; i < WS_FUSE; i++) {
    uint64_t now;
    int rc;
    if (!s->used || s->pcb == NULL) {
      return;
    }
    (void)absorb_ws(s);
    if (s->ws.sending) {
      int d = drain_ws(s);
      if (d == 0) {
        return;
      }
      if (d < 0) {
        close_slot(s);
        return;
      }
      now = now_ms();
      ws_queued(&s->ws, s->buf, &s->filled, (uint32_t)now, (uint32_t)(now >> 32));
      if (!s->used || s->pcb == NULL) {
        return;
      }
      if (s->ws.state == WS_ST_DEAD) {
        (void)tcp_output(s->pcb);
        close_slot(s);
        return;
      }
      continue;
    }
    now = now_ms();
    rc = ws_step(&s->ws, s->buf, &s->filled, s->msg, (uint32_t)now, (uint32_t)(now >> 32),
                 s->eof);
    if (rc < 0 || s->ws.state == WS_ST_DEAD) {
      if (s->pcb != NULL) {
        (void)tcp_output(s->pcb);
      }
      close_slot(s);
      return;
    }
    if (s->ws.sending) {
      continue;
    }
    if (rc == 0) {
      if (s->held != NULL && absorb_ws(s)) {
        continue;
      }
      return;
    }
  }
  uart_puts("fuse\n");
}

static void pump(struct slot *s) {
  int i;
  if (!s->used || s->pcb == NULL || s->in_pump) {
    return;
  }
  s->in_pump = 1;
  (void)tcp_output(s->pcb);
  for (i = 0; i < FUSE; i++) {
    uint32_t phase;
    int drained;
    if (!s->used || s->pcb == NULL) {
      goto out;
    }
    if (s->resp != NULL) {
      drained = drain(s);
      if (drained == 0) {
        goto out;
      }
      if (drained < 0) {
        if (s->ws_arm) {
          close_slot(s);
          goto out;
        }
        call_fact(s, FACT_FAIL, 0, 0);
        close_slot(s);
        goto out;
      }
      if (s->ws_arm) {
        s->resp = NULL;
        s->resp_off = 0;
        s->resp_len = 0;
        s->ws_arm = 0;
        enter_ws(s);
        ws_service(s);
        goto out;
      }
      if (s->close_after) {
        (void)tcp_output(s->pcb);
        close_slot(s);
        goto out;
      }
      report_wrote(s);
      continue;
    }
    if (s->ws_mode) {
      ws_service(s);
      goto out;
    }
    phase = s->st[S_PHASE];
    if ((phase == 2u || phase == 5u) && s->st[S_PHASE + 1] == 0u) {
      close_slot(s);
      goto out;
    }
    if (reading_phase(phase) && (s->filled != 0u || s->eof) &&
        (s->offered != s->filled || s->offered_eof != s->eof)) {
      uint32_t fact = s->eof ? FACT_PEER : FACT_BYTES;
      s->offered = s->filled;
      s->offered_eof = s->eof;
      call_fact(s, fact, 0, 0);
      apply_fresh(s, 0, 0, 0, 0);
      continue;
    }
    if (wake_due(s) &&
        (phase == 0u || phase == 4u || phase == 6u || phase == 7u || phase == 8u)) {
      call_fact(s, FACT_NOW, 0, 0);
      apply_fresh(s, 0, 0, 0, 0);
      continue;
    }
    goto out;
  }
  uart_puts("fuse\n");
out:
  s->in_pump = 0;
}

static err_t recv_cb(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
  struct slot *s = arg;
  uint16_t n;
  (void)err;
  if (s == NULL || !s->used) {
    if (p != NULL) {
      pbuf_free(p);
    }
    return ERR_OK;
  }
  if (p == NULL) {
    s->eof = 1;
    pump(s);
    return ERR_OK;
  }
  if (s->ws_mode || s->ws_arm) {
    if (s->held != NULL) {
      pbuf_cat(s->held, p);
    } else {
      s->held = p;
      s->held_off = 0;
    }
    pump(s);
    return ERR_OK;
  }
  n = p->tot_len;
  {
    uint16_t space = (uint16_t)(BUF_N - s->filled);
    uint16_t take = n;
    int dropped = 0;
    if (s->filled >= BUF_N) {
      take = 0;
    } else if (take > space) {
      take = space;
    }
    if (take < n) {
      dropped = 1;
    }
    if (take > 0u) {
      pbuf_copy_partial(p, s->buf + s->filled, take, 0);
      s->filled = (uint16_t)(s->filled + take);
    }
    tcp_recved(pcb, n);
    pbuf_free(p);
    pump(s);
    /* Bytes past the buffer are not stored. The step has no separate
       host-buffer event. What remains is an unfinished tail: eof is
       the fact that turns status-need-more into 400. A header block
       already past the header limit was classified on the bytes fact. */
    if (dropped && s->used && s->pcb != NULL) {
      s->eof = 1;
      s->offered_eof = 0;
      pump(s);
    }
  }
  return ERR_OK;
}

static void err_cb(void *arg, err_t err) {
  struct slot *s = arg;
  (void)err;
  if (s == NULL) {
    return;
  }
  if (s->held != NULL) {
    pbuf_free(s->held);
    s->held = NULL;
  }
  s->pcb = NULL;
  s->used = 0;
  s->ws_mode = 0;
  s->ws_arm = 0;
}

static err_t poll_cb(void *arg, struct tcp_pcb *pcb) {
  (void)pcb;
  if (arg != NULL) {
    pump(arg);
  }
  return ERR_OK;
}

static err_t sent_cb(void *arg, struct tcp_pcb *pcb, u16_t len) {
  (void)pcb;
  (void)len;
  if (arg != NULL) {
    pump(arg);
  }
  return ERR_OK;
}

static err_t accept_cb(void *arg, struct tcp_pcb *pcb, err_t err) {
  int i;
  (void)arg;
  if (err != ERR_OK || pcb == NULL) {
    return ERR_VAL;
  }
  for (i = 0; i < N_CONN; i++) {
    if (!slots[i].used) {
      memset(&slots[i], 0, sizeof slots[i]);
      slots[i].used = 1;
      slots[i].pcb = pcb;
      slots[i].offered = 0xffffu;
      tcp_arg(pcb, &slots[i]);
      tcp_recv(pcb, recv_cb);
      tcp_sent(pcb, sent_cb);
      tcp_err(pcb, err_cb);
      tcp_poll(pcb, poll_cb, 4);
      tcp_nagle_disable(pcb);
      call_fact(&slots[i], FACT_ACCEPTED, 0, 0);
      apply_fresh(&slots[i], 0, 0, 0, 0);
      return ERR_OK;
    }
  }
  tcp_abort(pcb);
  return ERR_ABRT;
}

static int httpd_listen(void) {
  struct tcp_pcb *pcb = tcp_new();
  struct tcp_pcb *listen;
  if (pcb == NULL) {
    return -1;
  }
  if (tcp_bind(pcb, IP_ADDR_ANY, 80) != ERR_OK) {
    if (tcp_close(pcb) != ERR_OK) {
      tcp_abort(pcb);
    }
    return -1;
  }
  /* tcp_listen frees pcb only on success. On failure the bound PCB
     is still ours. */
  listen = tcp_listen(pcb);
  if (listen == NULL) {
    if (tcp_close(pcb) != ERR_OK) {
      tcp_abort(pcb);
    }
    return -1;
  }
  tcp_accept(listen, accept_cb);
  return 0;
}

int main(void) {
  struct netif netif;
  uint32_t last = 0;
  uart_init();
  systick_init();
  lwip_init();
  memset(&netif, 0, sizeof netif);
  if (lan9118_bringup(&netif) != 0) {
    uart_puts("lan\n");
    for (;;) {
    }
  }
  if (httpd_listen() != 0) {
    uart_puts("tcp\n");
    for (;;) {
    }
  }
  uart_puts("ready\n");
  for (;;) {
    uint32_t used;
    lan9118_poll(&netif);
    sys_check_timeouts();
    (void)now_ms();
    used = stack_used();
    if (used != last) {
      uart_puts("stack ");
      uart_u32(used);
      uart_puts("\n");
      last = used;
    }
  }
}
