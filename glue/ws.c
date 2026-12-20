#include "ws.h"
#include "muro_limits.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* WebSocket glue. The books decide the handshake, every frame header,
   message state, Close payloads, and UTF-8. This file joins repeated
   header lines, computes Sec-WebSocket-Accept, unmasks, copies
   fragments into the message buffer, encodes unmasked server frames,
   and runs the idle and close-wait clocks.

   Head is seven U64 words (kind, code, fin, op, len, hlen, masked),
   returned through a hidden pointer. kind 0 is ok, 1 is need more,
   2 is fail, and a failure zeros len and hlen. The wire length used
   to discard a rejected payload is read here, because the book does
   not return it. op in the Head is the 4-bit opcode. ws_frame_opOf maps it to
   the Op tag the other frame runs take.

   Slice results come back in r0/r1, so versionView, headerName, and
   headerValue go through trampolines. The other runs match AAPCS
   from C: a U64 uses an even register pair, and a word after a U64
   is stacked when r0-r3 are full. */

#define H_OK 0u
#define H_MORE 1u
#define H_FAIL 2u

#define OP_CONT 0u
#define OP_TEXT 1u
#define OP_BINARY 2u
#define OP_CLOSE 3u
#define OP_PING 4u
#define OP_PONG 5u

#define FR_IDLE 0u

#define FF_NONE 0u
#define FF_UNSTARTED 1u

#define CL_EMPTY 0u
#define CL_OK 1u

#define U_ACCEPT 0u
#define U_REJECT 8u

#define UP_OK 0u

#define WIRE_CONT 0u
#define WIRE_CLOSE 8u
#define WIRE_PING 9u
#define WIRE_PONG 10u

/* 1001 has no book source: frame.muro names 1000, 1002, 1007, and 1009
   only. The idle Close is a glue decision with this one literal. The
   other codes come from the book (ws_frame_codeProtocol, ws_frame_codeInvalid,
   ws_frame_codeTooBig) or from the Head and ws_frame_closeReply the book returned. */
#define CLOSE_GOING_AWAY 1001u
#define CLOSE_PROTOCOL ((unsigned)ws_frame_codeProtocol())
#define CLOSE_INVALID ((unsigned)ws_frame_codeInvalid())
#define CLOSE_TOO_BIG ((unsigned)ws_frame_codeTooBig())

extern void muro_method_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern void muro_version_view(const uint8_t *p, uint32_t n, uint32_t *out);
extern void muro_header_name(const uint8_t *p, uint32_t n, uint64_t index, uint32_t *out);
extern void muro_header_value(const uint8_t *p, uint32_t n, uint64_t index, uint32_t *out);
extern uint64_t headerCount(const uint8_t *p, uint32_t n);
/* 0 is the request book's true. */
extern uint32_t nameEq(const uint8_t *a, uint32_t an, const uint8_t *b, uint32_t bn);

extern uint32_t ws_upgrade_isUpgrade(const uint8_t *p, uint32_t n);
extern uint32_t ws_upgrade_upgradeCheck(const uint8_t *method, uint32_t method_n,
                             const uint8_t *version, uint32_t version_n,
                             const uint8_t *upgrade, uint32_t upgrade_n,
                             const uint8_t *connection, uint32_t connection_n,
                             const uint8_t *host, uint32_t host_n,
                             const uint8_t *wsver, uint32_t wsver_n, uint64_t nver,
                             const uint8_t *key, uint32_t key_n, uint64_t nkey);
extern uint64_t ws_upgrade_upgradeStatus(uint32_t tag);

extern void ws_frame_parseHead(uint32_t *out, const uint8_t *p, uint32_t n, uint32_t role,
                      uint64_t max_len);
extern uint32_t ws_frame_opOf(uint64_t wire);
extern uint32_t ws_frame_isControl(uint32_t op);
extern uint32_t ws_frame_fragFault(uint32_t frag, uint32_t op, uint32_t fin);
extern uint32_t ws_frame_fragNext(uint32_t frag, uint32_t op, uint32_t fin);
extern uint32_t ws_frame_fragTextual(uint32_t frag, uint32_t op);
extern uint32_t ws_frame_closeKind(uint64_t len, uint64_t code, uint32_t reason_ok);
extern uint64_t ws_frame_closeReply(uint32_t kind, uint64_t code);
extern uint32_t ws_utf8_utf8Step(uint32_t state, uint32_t byte);
extern uint64_t ws_frame_codeProtocol(void);
extern uint64_t ws_frame_codeInvalid(void);
extern uint64_t ws_frame_codeTooBig(void);

struct view {
  const uint8_t *p;
  uint32_t n;
  uint32_t lines;
  const uint8_t *first;
  uint32_t first_n;
};

struct parsed {
  uint32_t kind;
  uint32_t code;
  uint32_t fin;
  uint32_t opwire;
  uint32_t len;
  uint32_t hlen;
  uint32_t masked;
};

static const char WS_GUID[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static uint32_t rol(uint32_t x, unsigned n) {
  return (x << n) | (x >> (32u - n));
}

static void sha1_block(uint32_t h[5], const uint8_t blk[64]) {
  uint32_t w[80];
  unsigned i;
  for (i = 0; i < 16u; i++) {
    w[i] = ((uint32_t)blk[i * 4u] << 24) | ((uint32_t)blk[i * 4u + 1u] << 16) |
           ((uint32_t)blk[i * 4u + 2u] << 8) | (uint32_t)blk[i * 4u + 3u];
  }
  for (i = 16u; i < 80u; i++) {
    w[i] = rol(w[i - 3u] ^ w[i - 8u] ^ w[i - 14u] ^ w[i - 16u], 1u);
  }
  {
    uint32_t a = h[0];
    uint32_t b = h[1];
    uint32_t c = h[2];
    uint32_t d = h[3];
    uint32_t e = h[4];
    for (i = 0; i < 80u; i++) {
      uint32_t f;
      uint32_t k;
      uint32_t t;
      if (i < 20u) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      } else if (i < 40u) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      } else if (i < 60u) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      t = rol(a, 5u) + f + e + k + w[i];
      e = d;
      d = c;
      c = rol(b, 30u);
      b = a;
      a = t;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
  }
}

struct sha1 {
  uint32_t h[5];
  uint8_t blk[64];
  uint32_t nblk;
  uint32_t total;
};

static void sha1_init(struct sha1 *s) {
  s->h[0] = 0x67452301u;
  s->h[1] = 0xEFCDAB89u;
  s->h[2] = 0x98BADCFEu;
  s->h[3] = 0x10325476u;
  s->h[4] = 0xC3D2E1F0u;
  s->nblk = 0;
  s->total = 0;
}

static void sha1_feed(struct sha1 *s, const uint8_t *p, uint32_t n) {
  uint32_t i = 0;
  s->total += n;
  while (i < n) {
    s->blk[s->nblk++] = p[i++];
    if (s->nblk == 64u) {
      sha1_block(s->h, s->blk);
      s->nblk = 0;
    }
  }
}

static void sha1_done(struct sha1 *s, uint8_t out[20]) {
  uint32_t bits_hi = 0;
  uint32_t bits_lo = s->total << 3;
  unsigned i;
  if (s->total > (0xffffffffu >> 3)) {
    bits_hi = s->total >> 29;
  }
  s->blk[s->nblk++] = 0x80u;
  if (s->nblk > 56u) {
    while (s->nblk < 64u) {
      s->blk[s->nblk++] = 0;
    }
    sha1_block(s->h, s->blk);
    s->nblk = 0;
  }
  while (s->nblk < 56u) {
    s->blk[s->nblk++] = 0;
  }
  for (i = 0; i < 4u; i++) {
    s->blk[s->nblk++] = (uint8_t)(bits_hi >> (8u * (3u - i)));
  }
  for (i = 0; i < 4u; i++) {
    s->blk[s->nblk++] = (uint8_t)(bits_lo >> (8u * (3u - i)));
  }
  sha1_block(s->h, s->blk);
  for (i = 0; i < 5u; i++) {
    out[i * 4u] = (uint8_t)(s->h[i] >> 24);
    out[i * 4u + 1u] = (uint8_t)(s->h[i] >> 16);
    out[i * 4u + 2u] = (uint8_t)(s->h[i] >> 8);
    out[i * 4u + 3u] = (uint8_t)s->h[i];
  }
}

static void b64_20(const uint8_t in[20], char out[29]) {
  unsigned i;
  unsigned o = 0;
  for (i = 0; i + 2u < 20u; i += 3u) {
    uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1u] << 8) | in[i + 2u];
    out[o++] = B64[(v >> 18) & 63u];
    out[o++] = B64[(v >> 12) & 63u];
    out[o++] = B64[(v >> 6) & 63u];
    out[o++] = B64[v & 63u];
  }
  {
    uint32_t v = ((uint32_t)in[18] << 16) | ((uint32_t)in[19] << 8);
    out[o++] = B64[(v >> 18) & 63u];
    out[o++] = B64[(v >> 12) & 63u];
    out[o++] = B64[(v >> 6) & 63u];
    out[o++] = '=';
  }
  out[o] = 0;
}

static int accept_of(const uint8_t *key, uint32_t key_n, char out[29]) {
  struct sha1 s;
  uint8_t md[20];
  while (key_n > 0u && (key[0] == ' ' || key[0] == '\t')) {
    key++;
    key_n--;
  }
  while (key_n > 0u && (key[key_n - 1u] == ' ' || key[key_n - 1u] == '\t')) {
    key_n--;
  }
  sha1_init(&s);
  sha1_feed(&s, key, key_n);
  sha1_feed(&s, (const uint8_t *)WS_GUID, (uint32_t)(sizeof WS_GUID - 1u));
  sha1_done(&s, md);
  b64_20(md, out);
  return 0;
}

static struct view view_at(const uint8_t *p, uint32_t n) {
  struct view v;
  v.p = p;
  v.n = n;
  v.lines = 0;
  v.first = p;
  v.first_n = n;
  return v;
}

/* Join every line of name with ",". One line stays a view into the
   request. Repeated lines are copied into scratch. 0 ok, -1 if the
   joined value does not fit. That limit is this file's, and the
   caller answers 400. */
static int collect(const uint8_t *req, uint32_t req_n, const char *name, struct view *v,
                   uint8_t *scratch, uint32_t *used, uint32_t cap) {
  uint64_t count = headerCount(req, req_n);
  uint64_t i;
  uint32_t namelen = (uint32_t)strlen(name);
  v->p = 0;
  v->n = 0;
  v->lines = 0;
  v->first = 0;
  v->first_n = 0;
  if (count > 0x00000000ffffffffu) {
    return -1;
  }
  for (i = 0; i < count; i++) {
    uint32_t nm[2];
    uint32_t val[2];
    const uint8_t *vp;
    uint32_t vn;
    muro_header_name(req, req_n, i, nm);
    if (nameEq((const uint8_t *)(uintptr_t)nm[0], nm[1], (const uint8_t *)name, namelen) !=
        0u) {
      continue;
    }
    muro_header_value(req, req_n, i, val);
    vp = (const uint8_t *)(uintptr_t)val[0];
    vn = val[1];
    if (v->lines == 0u) {
      v->first = vp;
      v->first_n = vn;
      v->p = vp;
      v->n = vn;
    } else {
      uint32_t need = vn + 1u;
      if (v->lines == 1u) {
        need += v->n;
      }
      if (*used + need > cap) {
        return -1;
      }
      if (v->lines == 1u) {
        memcpy(scratch + *used, v->p, v->n);
        v->p = scratch + *used;
        *used += v->n;
      }
      scratch[(*used)++] = ',';
      if (vn > 0u) {
        memcpy(scratch + *used, vp, vn);
      }
      *used += vn;
      v->n += 1u + vn;
    }
    v->lines++;
  }
  if (v->lines == 0u) {
    *v = view_at(0, 0);
  }
  return 0;
}

static int put_s(char *dst, uint32_t cap, uint32_t *n, const char *s) {
  uint32_t sn = (uint32_t)strlen(s);
  if (*n + sn + 1u > cap) {
    return -1;
  }
  memcpy(dst + *n, s, sn);
  *n += sn;
  dst[*n] = 0;
  return 0;
}

int ws_consider(const uint8_t *req, uint32_t req_n, uint8_t *scratch, uint32_t scratch_cap,
                char *dyn, uint32_t dyn_cap, uint16_t *dyn_len, uint32_t *status) {
  struct view up;
  struct view conn;
  struct view host;
  struct view ver;
  struct view key;
  uint32_t used = 0;
  uint32_t method[2];
  uint32_t version[2];
  uint32_t tag;
  uint64_t st;
  char accept[29];
  uint32_t n = 0;
  *dyn_len = 0;
  *status = 400u;
  if (collect(req, req_n, "upgrade", &up, scratch, &used, scratch_cap) != 0) {
    return 2;
  }
  if (up.lines == 0u || ws_upgrade_isUpgrade(up.p, up.n) == 0u) {
    return 0;
  }
  if (collect(req, req_n, "connection", &conn, scratch, &used, scratch_cap) != 0 ||
      collect(req, req_n, "host", &host, scratch, &used, scratch_cap) != 0 ||
      collect(req, req_n, "sec-websocket-version", &ver, scratch, &used, scratch_cap) != 0 ||
      collect(req, req_n, "sec-websocket-key", &key, scratch, &used, scratch_cap) != 0) {
    return 2;
  }
  muro_method_view(req, req_n, method);
  muro_version_view(req, req_n, version);
  tag = ws_upgrade_upgradeCheck((const uint8_t *)(uintptr_t)method[0], method[1],
                     (const uint8_t *)(uintptr_t)version[0], version[1], up.p, up.n, conn.p,
                     conn.n, host.p, host.n, ver.p, ver.n, ver.lines, key.p, key.n, key.lines);
  st = ws_upgrade_upgradeStatus(tag);
  *status = (uint32_t)st;
  if (st > 0xffffffffu) {
    *status = 400u;
    return 2;
  }
  if (tag != UP_OK) {
    return 2;
  }
  if (key.first == 0 || accept_of(key.first, key.first_n, accept) != 0) {
    *status = 400u;
    return 2;
  }
  if (put_s(dyn, dyn_cap, &n, "HTTP/1.1 101 Switching Protocols\r\n") != 0 ||
      put_s(dyn, dyn_cap, &n, "Upgrade: websocket\r\n") != 0 ||
      put_s(dyn, dyn_cap, &n, "Connection: Upgrade\r\n") != 0 ||
      put_s(dyn, dyn_cap, &n, "Sec-WebSocket-Accept: ") != 0 ||
      put_s(dyn, dyn_cap, &n, accept) != 0 || put_s(dyn, dyn_cap, &n, "\r\n\r\n") != 0) {
    *status = 400u;
    return 2;
  }
  *dyn_len = (uint16_t)n;
  *status = 101u;
  return 1;
}

static void add_ms(uint32_t *lo, uint32_t *hi, uint32_t now_lo, uint32_t now_hi, uint32_t ms) {
  uint64_t t = (((uint64_t)now_hi << 32) | now_lo) + ms;
  *lo = (uint32_t)t;
  *hi = (uint32_t)(t >> 32);
}

static int due(uint32_t lo, uint32_t hi, uint32_t now_lo, uint32_t now_hi) {
  uint64_t d;
  uint64_t n;
  if (lo == 0u && hi == 0u) {
    return 0;
  }
  d = ((uint64_t)hi << 32) | lo;
  n = ((uint64_t)now_hi << 32) | now_lo;
  return n >= d;
}

void ws_open(struct ws_eng *w, uint32_t now_lo, uint32_t now_hi) {
  memset(w, 0, sizeof *w);
  w->state = WS_ST_OPEN;
  w->utf8 = U_ACCEPT;
  w->want = 14;
  add_ms(&w->idle_lo, &w->idle_hi, now_lo, now_hi, WS_IDLE_MS);
}

void ws_touch(struct ws_eng *w, uint32_t now_lo, uint32_t now_hi) {
  if (w->state != WS_ST_OPEN) {
    return;
  }
  add_ms(&w->idle_lo, &w->idle_hi, now_lo, now_hi, WS_IDLE_MS);
}

static void compact(struct ws_eng *w, uint8_t *buf, uint16_t *filled) {
  if (w->pay_in_buf) {
    return;
  }
  if (w->rpos == 0u) {
    return;
  }
  if (w->rpos >= *filled) {
    *filled = 0;
    w->rpos = 0;
    return;
  }
  memmove(buf, buf + w->rpos, (size_t)(*filled - w->rpos));
  *filled = (uint16_t)(*filled - w->rpos);
  w->rpos = 0;
}

_Static_assert(MURO_WS_MAX_MESSAGE <= 0xffff, "server frames use at most the 16-bit length form");

static void begin_send(struct ws_eng *w, unsigned op, const uint8_t *p, uint16_t n) {
  uint8_t *h = w->hdr;
  uint8_t i = 0;
  h[i++] = (uint8_t)(0x80u | (op & 0x0fu));
  if (n < 126u) {
    h[i++] = (uint8_t)n;
  } else {
    /* Every payload this image sends is at most MURO_WS_MAX_MESSAGE, so
       the 16-bit form is the longest one. The 64-bit form is not needed. */
    h[i++] = 126;
    h[i++] = (uint8_t)(n >> 8);
    h[i++] = (uint8_t)n;
  }
  w->hdr_len = i;
  w->hdr_off = 0;
  w->pay = p;
  w->pay_len = n;
  w->pay_off = 0;
  w->sending = 1;
  w->close_tcp = 0;
  w->enter_wait = 0;
  w->pay_in_buf = 0;
  w->span = 0;
}

static void queue_close(struct ws_eng *w, unsigned code, int tcp_after) {
  w->close_body[0] = (uint8_t)(code >> 8);
  w->close_body[1] = (uint8_t)code;
  if (code == 0u) {
    begin_send(w, WIRE_CLOSE, 0, 0);
  } else {
    begin_send(w, WIRE_CLOSE, w->close_body, 2);
  }
  if (tcp_after) {
    w->close_tcp = 1;
  } else {
    w->enter_wait = 1;
  }
}

static void arm_wait(struct ws_eng *w, uint32_t now_lo, uint32_t now_hi) {
  w->state = WS_ST_WAIT;
  w->idle_lo = 0;
  w->idle_hi = 0;
  add_ms(&w->wait_lo, &w->wait_hi, now_lo, now_hi, WS_CLOSE_WAIT_MS);
}

void ws_queued(struct ws_eng *w, uint8_t *buf, uint16_t *filled, uint32_t now_lo,
               uint32_t now_hi) {
  w->sending = 0;
  w->pay = 0;
  w->pay_in_buf = 0;
  if (w->span != 0u) {
    uint32_t next = (uint32_t)w->rpos + w->span;
    w->span = 0;
    if (next > *filled) {
      next = *filled;
    }
    w->rpos = (uint16_t)next;
  }
  compact(w, buf, filled);
  if (w->close_tcp) {
    w->state = WS_ST_DEAD;
    return;
  }
  if (w->enter_wait) {
    w->enter_wait = 0;
    arm_wait(w, now_lo, now_hi);
    if (w->peer_closed) {
      w->state = WS_ST_DEAD;
    }
    return;
  }
  ws_touch(w, now_lo, now_hi);
}

/* Header size and payload length from the wire, so a rejected frame
   can be discarded without being stored. 1 when both are known, 0
   when more header bytes are required, -1 when the length is not a
   count this image can skip (the top bit is set, or it does not fit
   in 32 bits). */
static int wire_header(const uint8_t *p, uint32_t n, uint32_t *hlen, uint32_t *plen) {
  uint32_t len7;
  uint32_t h;
  uint32_t L;
  int masked;
  if (n < 2u) {
    return 0;
  }
  len7 = p[1] & 0x7fu;
  masked = (p[1] & 0x80u) != 0;
  if (len7 == 126u) {
    if (n < 4u) {
      return 0;
    }
    L = ((uint32_t)p[2] << 8) | p[3];
    h = 4u;
  } else if (len7 == 127u) {
    unsigned i;
    if (n < 10u) {
      return 0;
    }
    if ((p[2] & 0x80u) != 0) {
      return -1;
    }
    for (i = 2; i < 6u; i++) {
      if (p[i] != 0) {
        return -1;
      }
    }
    L = ((uint32_t)p[6] << 24) | ((uint32_t)p[7] << 16) | ((uint32_t)p[8] << 8) | p[9];
    h = 10u;
  } else {
    L = len7;
    h = 2u;
  }
  if (masked) {
    h += 4u;
  }
  *hlen = h;
  *plen = L;
  return 1;
}

static void drop_front(struct ws_eng *w, uint8_t *buf, uint16_t *filled, uint32_t n) {
  uint32_t have = (uint32_t)(*filled - w->rpos);
  if (n > have) {
    n = have;
  }
  w->rpos = (uint16_t)(w->rpos + n);
  compact(w, buf, filled);
}

static uint32_t utf8_feed(uint32_t st, const uint8_t *p, uint32_t n) {
  uint32_t i = 0;
  while (i < n) {
    if (st == U_ACCEPT) {
      while (i < n && p[i] < 0x80u) {
        i++;
      }
      if (i == n) {
        break;
      }
    }
    st = ws_utf8_utf8Step(st, p[i]);
    if (st == U_REJECT) {
      break;
    }
    i++;
  }
  return st;
}

static void unmask(uint8_t *p, const uint8_t *key, uint32_t from, uint32_t to) {
  uint32_t i;
  for (i = from; i < to; i++) {
    p[i] = (uint8_t)(p[i] ^ key[i & 3u]);
  }
}

static int load_head(const uint8_t *p, uint32_t n, struct parsed *h) {
  uint32_t raw[14] __attribute__((aligned(8)));
  uint32_t take = n < 14u ? n : 14u;
  unsigned i;
  memset(raw, 0, sizeof raw);
  ws_frame_parseHead(raw, p, take, 0u, (uint64_t)MURO_WS_MAX_MESSAGE);
  for (i = 1; i < 14u; i += 2u) {
    if (raw[i] != 0u && i != 9u) {
      /* A high half other than the payload length is not a header
         this image can apply. Length is checked by the book against
         the cap, so a success has a small len too. */
      return -1;
    }
  }
  h->kind = raw[0];
  h->code = raw[2];
  h->fin = raw[4];
  h->opwire = raw[6];
  h->len = raw[8];
  h->hlen = raw[10];
  h->masked = raw[12];
  if (raw[9] != 0u) {
    h->len = 0xffffffffu;
  }
  return 0;
}

static int too_big(uint32_t base, uint32_t len) {
  if (len > MURO_WS_MAX_MESSAGE) {
    return 1;
  }
  if (base > MURO_WS_MAX_MESSAGE - len) {
    return 1;
  }
  return 0;
}

static void remember_skip(struct ws_eng *w, uint8_t *buf, uint16_t *filled, uint32_t hlen,
                          uint32_t plen) {
  uint32_t have = (uint32_t)(*filled - w->rpos);
  uint32_t past;
  uint32_t eat;
  if (have < hlen) {
    uint32_t rem_hdr = hlen - have;
    if (plen > 0xffffffffu - rem_hdr) {
      w->skip_all = 1;
    } else {
      w->skip = rem_hdr + plen;
    }
    w->done = 0;
    drop_front(w, buf, filled, have);
    return;
  }
  past = have - hlen;
  eat = past < plen ? past : plen;
  w->skip = plen - eat;
  w->done = 0;
  drop_front(w, buf, filled, hlen + eat);
}

static int fail_open(struct ws_eng *w, unsigned code) {
  if (w->state == WS_ST_OPEN && !w->sending) {
    queue_close(w, code, 0);
    return 1;
  }
  return 0;
}

int ws_step(struct ws_eng *w, uint8_t *buf, uint16_t *filled, uint8_t *msg, uint32_t now_lo,
            uint32_t now_hi, int eof) {
  uint32_t have;
  struct parsed h;
  const uint8_t *base;
  uint32_t op;
  uint8_t *pay;
  const uint8_t *key;
  if (w->state == WS_ST_DEAD) {
    return -1;
  }
  if (w->rpos > *filled) {
    w->rpos = *filled;
  }
  if (w->skip_all) {
    drop_front(w, buf, filled, (uint32_t)(*filled - w->rpos));
    w->want = 0;
    if (eof || (w->state == WS_ST_WAIT && due(w->wait_lo, w->wait_hi, now_lo, now_hi))) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    return 0;
  }
  if (w->skip > 0u) {
    uint32_t avail = (uint32_t)(*filled - w->rpos);
    uint32_t eat = avail < w->skip ? avail : w->skip;
    w->skip -= eat;
    drop_front(w, buf, filled, eat);
    if (w->skip > 0u) {
      w->want = 0;
      if (eof || (w->state == WS_ST_WAIT && due(w->wait_lo, w->wait_hi, now_lo, now_hi))) {
        w->state = WS_ST_DEAD;
        return -1;
      }
      return 0;
    }
  }
  have = (uint32_t)(*filled - w->rpos);
  if (have == 0u) {
    w->want = 14;
    if (w->state == WS_ST_WAIT && due(w->wait_lo, w->wait_hi, now_lo, now_hi)) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    if (eof) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    if (w->state == WS_ST_OPEN && due(w->idle_lo, w->idle_hi, now_lo, now_hi)) {
      queue_close(w, CLOSE_GOING_AWAY, 0);
      return 1;
    }
    return 0;
  }
  base = buf + w->rpos;
  if (load_head(base, have, &h) != 0) {
    w->skip_all = 1;
    drop_front(w, buf, filled, have);
    fail_open(w, CLOSE_PROTOCOL);
    return 1;
  }
  if (h.kind == H_MORE) {
    w->want = have < 14u ? (uint16_t)(14u - have) : 0;
    if (w->want == 0u) {
      w->skip_all = 1;
      drop_front(w, buf, filled, have);
      fail_open(w, CLOSE_PROTOCOL);
      return 1;
    }
    if (eof) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    if (w->state == WS_ST_OPEN && due(w->idle_lo, w->idle_hi, now_lo, now_hi)) {
      queue_close(w, CLOSE_GOING_AWAY, 0);
      return 1;
    }
    if (w->state == WS_ST_WAIT && due(w->wait_lo, w->wait_hi, now_lo, now_hi)) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    return 0;
  }
  if (h.kind == H_FAIL) {
    uint32_t wh = 0;
    uint32_t wp = 0;
    int wr = wire_header(base, have, &wh, &wp);
    unsigned code = h.code ? h.code : CLOSE_PROTOCOL;
    int peer_close = (base[0] & 0x0Fu) == WIRE_CLOSE;
    if (wr == 0 && have < 14u) {
      w->want = (uint16_t)(14u - have);
      if (eof) {
        w->state = WS_ST_DEAD;
        return -1;
      }
      return 0;
    }
    if (wr == 1) {
      remember_skip(w, buf, filled, wh, wp);
    } else {
      w->skip_all = 1;
      drop_front(w, buf, filled, have < 14u ? have : 14u);
    }
    if (w->state == WS_ST_OPEN) {
      queue_close(w, code, peer_close);
    }
    return 1;
  }
  if (h.hlen < 2u || h.hlen > 14u || h.hlen > have || (h.masked && h.hlen < 6u)) {
    w->skip_all = 1;
    drop_front(w, buf, filled, have);
    fail_open(w, CLOSE_PROTOCOL);
    return 1;
  }
  if (h.len > MURO_WS_MAX_MESSAGE || h.opwire > 15u) {
    remember_skip(w, buf, filled, h.hlen, h.len > MURO_WS_MAX_MESSAGE ? h.len : 0);
    fail_open(w, h.len > MURO_WS_MAX_MESSAGE ? CLOSE_TOO_BIG : CLOSE_PROTOCOL);
    return 1;
  }
  op = ws_frame_opOf(h.opwire);
  if (w->state == WS_ST_OPEN && ws_frame_isControl(op) == 0u &&
      too_big(op == OP_CONT ? w->mlen : 0u, h.len)) {
    remember_skip(w, buf, filled, h.hlen, h.len);
    queue_close(w, CLOSE_TOO_BIG, 0);
    return 1;
  }
  if (w->state == WS_ST_OPEN && ws_frame_isControl(op) == 0u &&
      ws_frame_fragFault(w->frag, op, h.fin ? 1u : 0u) != FF_NONE) {
    remember_skip(w, buf, filled, h.hlen, h.len);
    queue_close(w, CLOSE_PROTOCOL, 0);
    return 1;
  }
  if (have < h.hlen + h.len) {
    uint32_t got = have - h.hlen;
    if (w->state == WS_ST_OPEN && ws_frame_isControl(op) == 0u && h.masked &&
        ws_frame_fragTextual(w->frag, op) != 0u) {
      pay = buf + w->rpos + h.hlen;
      key = buf + w->rpos + h.hlen - 4u;
      if (w->done == 0u && op == OP_TEXT) {
        w->utf8 = U_ACCEPT;
      }
      if (got > w->done) {
        unmask(pay, key, w->done, got);
        w->utf8 = utf8_feed(w->utf8, pay + w->done, got - w->done);
        w->done = (uint16_t)got;
      }
      if (w->utf8 == U_REJECT) {
        remember_skip(w, buf, filled, h.hlen, h.len);
        queue_close(w, CLOSE_INVALID, 0);
        return 1;
      }
    }
    w->want = (uint16_t)((h.hlen + h.len) - have);
    if (eof) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    if (w->state == WS_ST_OPEN && due(w->idle_lo, w->idle_hi, now_lo, now_hi)) {
      queue_close(w, CLOSE_GOING_AWAY, 0);
      return 1;
    }
    if (w->state == WS_ST_WAIT && due(w->wait_lo, w->wait_hi, now_lo, now_hi)) {
      w->state = WS_ST_DEAD;
      return -1;
    }
    return 0;
  }

  pay = buf + w->rpos + h.hlen;
  key = h.masked ? buf + w->rpos + h.hlen - 4u : 0;
  {
    uint32_t already = w->done;
    if (h.masked && h.len > already) {
      unmask(pay, key, already, h.len);
    }
    w->done = 0;
    w->want = 14;
    if (w->state != WS_ST_WAIT && ws_frame_isControl(op) == 0u && ws_frame_fragTextual(w->frag, op) != 0u) {
      if (op == OP_TEXT && already == 0u) {
        w->utf8 = U_ACCEPT;
      }
      if (h.len > already) {
        w->utf8 = utf8_feed(w->utf8, pay + already, h.len - already);
      }
      if (w->utf8 == U_REJECT || (h.fin && w->utf8 != U_ACCEPT)) {
        drop_front(w, buf, filled, h.hlen + h.len);
        w->mlen = 0;
        w->frag = FR_IDLE;
        queue_close(w, CLOSE_INVALID, 0);
        return 1;
      }
    }
  }

  if (w->state == WS_ST_WAIT) {
    if (op == OP_CLOSE) {
      w->peer_closed = 1;
      w->state = WS_ST_DEAD;
      return -1;
    }
    drop_front(w, buf, filled, h.hlen + h.len);
    return 1;
  }

  if (ws_frame_isControl(op) != 0u) {
    if (op == OP_PING) {
      begin_send(w, WIRE_PONG, pay, (uint16_t)h.len);
      w->pay_in_buf = 1;
      w->span = (uint16_t)(h.hlen + h.len);
      ws_touch(w, now_lo, now_hi);
      return 1;
    }
    if (op == OP_PONG) {
      drop_front(w, buf, filled, h.hlen + h.len);
      ws_touch(w, now_lo, now_hi);
      return 1;
    }
    if (op == OP_CLOSE) {
      uint64_t code = 0;
      uint32_t reason_ok = 1u;
      uint32_t kind;
      uint64_t reply;
      if (h.len >= 2u) {
        code = ((uint64_t)pay[0] << 8) | pay[1];
        if (h.len > 2u) {
          reason_ok = utf8_feed(U_ACCEPT, pay + 2, h.len - 2u) == U_ACCEPT ? 1u : 0u;
        }
      }
      kind = ws_frame_closeKind(h.len, code, reason_ok);
      reply = ws_frame_closeReply(kind, code);
      drop_front(w, buf, filled, h.hlen + h.len);
      if (kind == CL_EMPTY) {
        queue_close(w, 0u, 1);
        return 1;
      }
      if (kind == CL_OK) {
        queue_close(w, (unsigned)reply, 1);
        return 1;
      }
      queue_close(w, (unsigned)reply == 0u ? CLOSE_PROTOCOL : (unsigned)reply, 1);
      return 1;
    }
    drop_front(w, buf, filled, h.hlen + h.len);
    queue_close(w, CLOSE_PROTOCOL, 0);
    return 1;
  }

  w->frag = (uint8_t)ws_frame_fragNext(w->frag, op, h.fin ? 1u : 0u);
  if (op != OP_CONT) {
    w->mop = (uint8_t)h.opwire;
    w->mlen = 0;
  }
  if (h.fin && w->mlen == 0u) {
    begin_send(w, w->mop, pay, (uint16_t)h.len);
    w->pay_in_buf = 1;
    w->span = (uint16_t)(h.hlen + h.len);
    w->utf8 = U_ACCEPT;
    ws_touch(w, now_lo, now_hi);
    return 1;
  }
  if (w->mlen + h.len > MURO_WS_MAX_MESSAGE) {
    drop_front(w, buf, filled, h.hlen + h.len);
    w->mlen = 0;
    w->frag = FR_IDLE;
    queue_close(w, CLOSE_TOO_BIG, 0);
    return 1;
  }
  if (h.len > 0u) {
    memcpy(msg + w->mlen, pay, h.len);
  }
  w->mlen = (uint16_t)(w->mlen + h.len);
  drop_front(w, buf, filled, h.hlen + h.len);
  if (!h.fin) {
    ws_touch(w, now_lo, now_hi);
    return 1;
  }
  begin_send(w, w->mop, msg, w->mlen);
  w->utf8 = U_ACCEPT;
  w->mlen = 0;
  ws_touch(w, now_lo, now_hi);
  return 1;
}
