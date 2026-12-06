#include <stddef.h>
#include <stdint.h>

/* optnone keeps clang from turning these loops into memcpy, memset, or
   memmove calls. Those names are defined here. */

__attribute__((optnone, noinline)) void *memcpy(void *dst, const void *src, size_t n) {
  uint8_t *d = dst;
  const uint8_t *s = src;
  size_t i;
  for (i = 0; i < n; i++) {
    d[i] = s[i];
  }
  return dst;
}

__attribute__((optnone, noinline)) void *memset(void *dst, int c, size_t n) {
  uint8_t *d = dst;
  size_t i;
  for (i = 0; i < n; i++) {
    d[i] = (uint8_t)c;
  }
  return dst;
}

__attribute__((optnone, noinline)) void *memmove(void *dst, const void *src, size_t n) {
  uint8_t *d = dst;
  const uint8_t *s = src;
  size_t i;
  if (d == s || n == 0) {
    return dst;
  }
  if (d < s) {
    for (i = 0; i < n; i++) {
      d[i] = s[i];
    }
  } else {
    for (i = n; i > 0; i--) {
      d[i - 1] = s[i - 1];
    }
  }
  return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
  const uint8_t *x = a;
  const uint8_t *y = b;
  size_t i;
  for (i = 0; i < n; i++) {
    if (x[i] != y[i]) {
      return (int)x[i] - (int)y[i];
    }
  }
  return 0;
}

size_t strlen(const char *s) {
  size_t n = 0;
  while (s[n] != 0) {
    n++;
  }
  return n;
}

int strcmp(const char *a, const char *b) {
  while (*a != 0 && *a == *b) {
    a++;
    b++;
  }
  return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
  size_t i;
  for (i = 0; i < n; i++) {
    unsigned char ca = (unsigned char)a[i];
    unsigned char cb = (unsigned char)b[i];
    if (ca != cb || ca == 0) {
      return (int)ca - (int)cb;
    }
  }
  return 0;
}

int atoi(const char *s) {
  int n = 0;
  int sign = 1;
  while (*s == ' ' || *s == '\t') {
    s++;
  }
  if (*s == '-') {
    sign = -1;
    s++;
  } else if (*s == '+') {
    s++;
  }
  while (*s >= '0' && *s <= '9') {
    n = n * 10 + (*s - '0');
    s++;
  }
  return sign * n;
}
