#include "board.h"

#include "lwip/init.h"
#include "lwip/tcp.h"
#include "lwip/timeouts.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Glue for the emitted connection step (conn.step).
   The book chooses the phase, the action, keep-alive, and the origin:
   0 handler, 1 malformed (400), 2 unimplemented transfer coding (501).
   A reply with n1 set is a 4xx or 5xx, and the book then forces close.
   methodCode 1 is the book's well-formed unimplemented method (501).
   gt16384 of Content-Length is the request book's signal that the host
   answers 413 and does not read that body. Path and method bytes are the
   slices the book already cut; this file does not scan headers. */

/* One connection, 32768 byte buffer. The book calls an unfinished
   header block longer than 16384 malformed, and it still buffers a
   body of 16384. A header of 16384 plus that body is 32768 bytes.
   Four such buffers are 128 KiB. Two are 64 KiB before lwIP and the
   stack. One buffer stays inside the 48 KiB static target. A second
   simultaneous connection is refused. */
#define N_CONN 1
#define BUF_N 32768
#define FUSE 24

#define F_PHASE 0
#define F_KEEP 4
#define F_ACTION 8
#define F_ORIGIN 12
#define F_ENDOFF 22
#define F_MORE 24

enum {
  ACT_NONE = 0,
  ACT_READ = 1,
  ACT_WRITE = 2,
  ACT_CLOSE = 3,
  ACT_HANDLER = 4,
  PH_CLOSED = 4
};

extern void begin(uint32_t *out);
extern void muro_call_step(const uint32_t *st, const uint32_t *ev, uint32_t *out);
extern void muro_path_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern void muro_method_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern uint64_t methodCode(const uint8_t *p, uint32_t n);
extern uint64_t contentLength(const uint8_t *p, uint32_t n);
/* Bool from the book: constructor true is tag 0, false is tag 1. */
extern uint32_t gt16384(uint64_t n);

static const char RESP_200_KEEP[] =
    "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: keep-alive\r\n\r\nhello";
static const char RESP_200_CLOSE[] =
    "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nConnection: close\r\n\r\nhello";
static const char RESP_404[] =
    "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
static const char RESP_400[] =
    "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
static const char RESP_413[] =
    "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
static const char RESP_501[] =
    "HTTP/1.1 501 Not Implemented\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";

struct slot {
  uint32_t conn[26];
  uint32_t ev[14];
  uint8_t buf[BUF_N];
  struct tcp_pcb *pcb;
  const char *resp;
  uint16_t filled;
  uint16_t offered;
  uint16_t resp_off;
  uint8_t offered_eof;
  uint8_t eof;
  uint8_t used;
  uint8_t in_pump;
};

static struct slot slots[N_CONN] __attribute__((aligned(8)));
static uint32_t step_out[26];

static void ev_zero(struct slot *s) { memset(s->ev, 0, sizeof s->ev); }

static void take_step(struct slot *s) {
  muro_call_step(s->conn, s->ev, step_out);
  memcpy(s->conn, step_out, sizeof step_out);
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

static void choose_handler(struct slot *s) {
  uint32_t n = s->conn[F_ENDOFF];
  uint32_t span[2];
  uint64_t code;
  uint64_t length;
  int status;
  int bad;
  /* M1 serves GET only. The status line and the body stay in this file
     until response bytes can be written into a caller buffer
     (murolang/muro#399). The book still chooses keep-alive, the 400,
     and the 501. */
  if (n == 0u || n > s->filled) {
    n = s->filled;
  }
  length = contentLength(s->buf, n);
  code = methodCode(s->buf, n);
  if (gt16384(length) == 0u) {
    status = 413;
  } else if (code == 1u) {
    status = 501;
  } else if (code != 0u) {
    status = 400;
  } else {
    muro_method_view(s->buf, n, span);
    if (!slice_is(span, "GET")) {
      status = 501;
    } else {
      muro_path_view(s->buf, n, span);
      status = slice_is(span, "/") ? 200 : 404;
    }
  }
  bad = status >= 400;
  ev_zero(s);
  s->ev[0] = 6u;
  s->ev[6] = bad ? 1u : 0u;
  take_step(s);
  s->resp_off = 0;
  if (status == 200) {
    s->resp = s->conn[F_KEEP] == 0u ? RESP_200_KEEP : RESP_200_CLOSE;
  } else if (status == 404) {
    s->resp = RESP_404;
  } else if (status == 413) {
    s->resp = RESP_413;
  } else if (status == 501) {
    s->resp = RESP_501;
  } else {
    s->resp = RESP_400;
  }
  uart_puts("rsp ");
  uart_u32((uint32_t)status);
  uart_puts("\n");
}

static void compact(struct slot *s) {
  uint32_t end = s->conn[F_ENDOFF];
  uint32_t more = s->conn[F_MORE];
  if (more != 0u && end <= s->filled) {
    if (end > 0u && end < s->filled) {
      memmove(s->buf, s->buf + end, s->filled - end);
    }
    s->filled = (uint16_t)(s->filled - end);
  } else {
    s->filled = 0;
  }
  s->offered = 0xffffu;
  s->offered_eof = 0;
}

static void close_slot(struct slot *s) {
  struct tcp_pcb *pcb = s->pcb;
  s->pcb = NULL;
  s->used = 0;
  s->resp = NULL;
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

static void pump(struct slot *s) {
  int i;
  if (!s->used || s->pcb == NULL || s->in_pump) {
    return;
  }
  s->in_pump = 1;
  /* A previous tcp_output may have failed after the bytes were queued. */
  (void)tcp_output(s->pcb);
  for (i = 0; i < FUSE; i++) {
    uint32_t phase = s->conn[F_PHASE];
    uint32_t action = s->conn[F_ACTION];
    if (phase == PH_CLOSED || action == ACT_CLOSE) {
      close_slot(s);
      goto out;
    }
    if (action == ACT_HANDLER) {
      choose_handler(s);
      continue;
    }
    if (action == ACT_WRITE) {
      err_t err;
      uint16_t len;
      uint16_t left;
      uint16_t space;
      uint16_t chunk;
      u8_t flags;
      if (s->resp == NULL) {
        s->resp = s->conn[F_ORIGIN] == 2u ? RESP_501 : RESP_400;
        s->resp_off = 0;
        uart_puts("rsp ");
        uart_puts(s->conn[F_ORIGIN] == 2u ? "501\n" : "400\n");
      }
      len = (uint16_t)strlen(s->resp);
      if (s->resp_off > len) {
        s->resp_off = 0;
      }
      left = (uint16_t)(len - s->resp_off);
      space = tcp_sndbuf(s->pcb);
      chunk = left < space ? left : space;
      if (chunk == 0u) {
        goto out;
      }
      flags = TCP_WRITE_FLAG_COPY;
      if ((uint16_t)(s->resp_off + chunk) < len) {
        flags = (u8_t)(flags | TCP_WRITE_FLAG_MORE);
      }
      err = tcp_write(s->pcb, s->resp + s->resp_off, chunk, flags);
      if (err == ERR_MEM) {
        goto out;
      }
      if (err != ERR_OK) {
        close_slot(s);
        goto out;
      }
      s->resp_off = (uint16_t)(s->resp_off + chunk);
      err = tcp_output(s->pcb);
      if (err != ERR_OK && err != ERR_MEM) {
        /* The copy is queued. Poll and tcp_sent call tcp_output again. */
      }
      if (s->resp_off < len) {
        goto out;
      }
      s->resp_off = 0;
      ev_zero(s);
      s->ev[0] = 3u;
      take_step(s);
      s->resp = NULL;
      compact(s);
      continue;
    }
    if ((phase == 0u || phase == 3u) && (s->filled != 0u || s->eof)) {
      if (s->offered == s->filled && s->offered_eof == s->eof) {
        goto out;
      }
      s->offered = s->filled;
      s->offered_eof = s->eof;
      ev_zero(s);
      s->ev[2] = (uint32_t)(uintptr_t)s->buf;
      s->ev[3] = s->filled;
      s->ev[0] = s->eof ? 1u : 0u;
      take_step(s);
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
    /* Bytes past the buffer are not stored. conn has no host-buffer
       event. An unfinished slice longer than 16384 is already the
       book's malformed 400, and pump ran that before this point.
       What remains is an unfinished tail the book has not closed:
       eof is the event that turns status-need-more into that 400. */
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
  s->pcb = NULL;
  s->used = 0;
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
      begin(slots[i].conn);
      tcp_arg(pcb, &slots[i]);
      tcp_recv(pcb, recv_cb);
      tcp_sent(pcb, sent_cb);
      tcp_err(pcb, err_cb);
      tcp_poll(pcb, poll_cb, 4);
      tcp_nagle_disable(pcb);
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
    used = stack_used();
    if (used != last) {
      uart_puts("stack ");
      uart_u32(used);
      uart_puts("\n");
      last = used;
    }
  }
}
