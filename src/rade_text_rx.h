// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * rade_text_rx.h  --  decode the callsign of the other station (RADE V1, V2)
 *
 * Wire formats as in freedv-backend (see rade_eoo.h).  V1: end-of-over frame.
 * V2: aux data channel, one soft symbol per modem frame (branch radev2-dev).
 * The decoder is an own, small implementation: sum-product LDPC(112,56),
 * for V2 a sliding window with combining of repeated copies.
 */

#ifndef RADE_TEXT_RX_H
#define RADE_TEXT_RX_H

#include <math.h>
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"   // encoders, used by rade_tx.c
#include "rade_eoo.h"
#pragma GCC diagnostic pop

#define RADE_CALL_RX_SIZE 33          // up to 4 V2 blocks of 8 characters

// llr[] > 0: bit is more likely 0. Returns 1 if all parity checks are met.
static int rade_ldpc_decode(const float *llr, uint8_t *info, int max_iter) {
  int   var[RADE_EOO_SYMS][58], deg[RADE_EOO_SYMS];
  float c2v[RADE_EOO_SYMS][58], post[RADE_TEXT_BITS];

  for (int c = 0; c < RADE_EOO_SYMS; c++) {
    int n = 0;

    for (int j = 0; j < RADE_EOO_SYMS; j++) {
      if ((rade_eoo_ha[c] >> j) & 1) { var[c][n++] = j; }
    }

    var[c][n++] = RADE_EOO_SYMS + c;

    if (c > 0) { var[c][n++] = RADE_EOO_SYMS + c - 1; }

    deg[c] = n;

    for (int e = 0; e < n; e++) { c2v[c][e] = 0.0f; }
  }

  for (int v = 0; v < RADE_TEXT_BITS; v++) { post[v] = llr[v]; }

  for (int it = 0; it < max_iter; it++) {
    for (int c = 0; c < RADE_EOO_SYMS; c++) {      // layered schedule
      float t[58], in[58], prod = 1.0f;
      int   zeros = 0, zpos = -1;

      for (int e = 0; e < deg[c]; e++) {
        in[e] = post[var[c][e]] - c2v[c][e];
        t[e] = tanhf(0.5f * in[e]);

        if (fabsf(t[e]) < 1e-12f) { zeros++; zpos = e; } else { prod *= t[e]; }
      }

      for (int e = 0; e < deg[c]; e++) {
        float p;

        if (zeros == 0) { p = prod / t[e]; }
        else { p = (zeros == 1 && e == zpos) ? prod : 0.0f; }

        if (p >  0.9999999f) { p =  0.9999999f; }

        if (p < -0.9999999f) { p = -0.9999999f; }

        c2v[c][e] = 2.0f * atanhf(p);
        post[var[c][e]] = in[e] + c2v[c][e];
      }
    }

    int ok = 1;

    for (int c = 0; c < RADE_EOO_SYMS && ok; c++) {
      int parity = 0;

      for (int e = 0; e < deg[c]; e++) { parity ^= (post[var[c][e]] < 0.0f); }

      ok = !parity;
    }

    if (ok) {
      for (int v = 0; v < RADE_EOO_SYMS; v++) { info[v] = post[v] < 0.0f; }

      return 1;
    }
  }

  return 0;
}

static uint64_t rade_get_bits(const uint8_t *bit, int start, int n) {
  uint64_t v = 0;

  for (int i = 0; i < n; i++) { v |= (uint64_t)bit[start + i] << i; }

  return v;
}

// V1: eoo[0..n-1] as returned by rade_rx(). Returns 1 and fills call[].
static int rade_v1_text_decode(const float *eoo, int n, char *call) {
  float   llr[RADE_TEXT_BITS], amp[RADE_EOO_SYMS], mean = 0.0f, noise = 0.0f;
  uint8_t info[RADE_EOO_SYMS], code[RADE_EOO_CHARS];
  int     cnt = 0;

  if (n < 2 * RADE_EOO_SYMS) { return 0; }

  for (int i = 0; i < RADE_EOO_SYMS; i++) {
    amp[i] = hypotf(eoo[2 * i], eoo[2 * i + 1]);
    mean += amp[i];
  }

  mean /= RADE_EOO_SYMS;

  if (!(mean > 0.0f)) { return 0; }

  // the unused symbols are a known (1,0): measure the noise there
  for (int i = RADE_EOO_SYMS; i < n / 2; i++) {
    float a = hypotf(eoo[2 * i], eoo[2 * i + 1]);

    if (a > 0.0f) {
      float re = 1.0f - eoo[2 * i] / a, im = eoo[2 * i + 1] / a;
      noise += re * re + im * im;
      cnt += 2;
    }
  }

  noise = (cnt > 1) ? noise / (cnt - 1) : 0.25f;

  if (noise < 0.02f) { noise = 0.02f; }

  for (int i = 0; i < RADE_EOO_SYMS; i++) {   // bit pair i is in symbol (37 i) % 56
    int   j = (37 * i) % RADE_EOO_SYMS;
    float re = eoo[2 * j] / mean, im = eoo[2 * j + 1] / mean;
    float k = 2.0f * (amp[j] / mean) / noise;
    float x = k * (fmaxf(re, im) - fmaxf(-re, -im));
    float y = k * (fmaxf(re, -im) - fmaxf(-re, im));
    llr[2 * i] = isfinite(x) ? x : 0.0f;
    llr[2 * i + 1] = isfinite(y) ? y : 0.0f;
  }

  if (!rade_ldpc_decode(llr, info, 30)) { return 0; }

  uint64_t acc = rade_get_bits(info, 0, 56);

  for (int i = 0; i < RADE_EOO_CHARS; i++) { code[i] = (acc >> (8 + 6 * i)) & 63; }

  int len = 0;

  while (len < RADE_EOO_CHARS && code[len] != 0) { len++; }

  if (len == 0 || rade_eoo_crc(code, len) != (uint8_t)acc) { return 0; }

  int out = 0;

  for (int i = 0; i < len; i++) {
    int c = code[i];

    if (c <= 9) { call[out++] = c + 37; }
    else if (c <= 19) { call[out++] = c - 10 + '0'; }
    else if (c <= 45) { call[out++] = c - 20 + 'A'; }
    else if (c == 46) { call[out++] = '/'; }
  }

  call[out] = 0;
  return out > 0;
}

typedef struct {
  float win[RADE_TEXT_BITS];          // last 112 soft symbols
  float acc[RADE_TEXT_BITS];          // same positions, repeated copies added up
  unsigned long count;
  char     part[4][RADE_EOO_CHARS];   // blocks of a long message
  unsigned have;
  int      wait;                      // symbols to skip after a decode
} rade_v2_rx_t;

static void rade_v2_text_reset(rade_v2_rx_t *r) { memset(r, 0, sizeof(*r)); }

static int rade_v2_try(const float *buf, unsigned long count, uint8_t *info) {
  float llr[RADE_TEXT_BITS], mean = 0.0f, var = 0.0f;

  for (int i = 0; i < RADE_TEXT_BITS; i++) { mean += fabsf(buf[i]); }

  mean /= RADE_TEXT_BITS;

  if (!(mean > 0.0f)) { return 0; }

  for (int i = 0; i < RADE_TEXT_BITS; i++) {
    float d = fabsf(buf[i]) / mean - 1.0f;
    var += d * d;
  }

  var /= RADE_TEXT_BITS;

  if (var < 0.05f) { var = 0.05f; }

  for (int i = 0; i < RADE_TEXT_BITS; i++) {
    // bit i was sent at position (37 i) % 112; the oldest symbol is at count % 112
    float y = buf[(count + (37 * i) % RADE_TEXT_BITS) % RADE_TEXT_BITS] / mean;
    llr[i] = 2.0f * y * fabsf(y) / var;
  }

  return rade_ldpc_decode(llr, info, 10);
}

// V2: one soft symbol per modem frame. Returns 1 and fills call[] on a decode.
static int rade_v2_text_symbol(rade_v2_rx_t *r, float sym, char *call) {
  uint8_t info[RADE_EOO_SYMS];
  int     p = r->count % RADE_TEXT_BITS;

  if (!isfinite(sym)) { sym = 0.0f; }

  r->win[p] = sym;
  r->acc[p] = 0.7f * r->acc[p] + sym;
  r->count++;

  if (r->wait > 0) { r->wait--; return 0; }

  if (r->count < RADE_TEXT_BITS) { return 0; }

  int ok = rade_v2_try(r->win, r->count, info);

  if (!ok && r->count >= 2 * RADE_TEXT_BITS) { ok = rade_v2_try(r->acc, r->count, info); }

  if (!ok) { return 0; }

  int      last = info[8], block = (int)rade_get_bits(info, 9, 2);
  uint64_t packed = rade_get_bits(info, 11, 42);
  uint8_t  buf[1 + RADE_EOO_CHARS];
  buf[0] = (uint8_t)(block | (last ? 4 : 0));

  for (int i = RADE_EOO_CHARS - 1; i >= 0; i--) {
    buf[1 + i] = packed % 38;
    packed /= 38;
  }

  if (rade_eoo_crc(buf, sizeof(buf)) != (uint8_t)rade_get_bits(info, 0, 8)) { return 0; }

  r->wait = RADE_TEXT_BITS / 2;

  if (block == 0) { r->have = 0; }

  for (int i = 0; i < RADE_EOO_CHARS; i++) {
    int c = buf[1 + i];
    r->part[block][i] = (c >= 1 && c <= 10) ? '0' + c - 1 : (c >= 11 && c <= 36) ? 'A' + c - 11
                        : (c == 37) ? '/' : 0;
  }

  r->have |= 1u << block;

  if (!last || r->have != (1u << (block + 1)) - 1) { return 0; }

  int out = 0;

  for (int b = 0; b <= block; b++) {
    for (int i = 0; i < RADE_EOO_CHARS && r->part[b][i] != 0; i++) { call[out++] = r->part[b][i]; }
  }

  call[out] = 0;
  r->have = 0;
  return out > 0;
}

#endif
