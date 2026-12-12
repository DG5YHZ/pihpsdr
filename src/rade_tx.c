// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * rade_tx.c  --  RADE (FreeDV) transmit path for piHPSDR   (see rade_tx.h)
 *
 * Signal flow:
 *   48 kHz mic --FIR/3--> 16 kHz --LPCNet features--> rade_tx() --> 8 kHz IQ
 *   --real part, FIR*6--> 48 kHz --> output buffer --> TX audio input
 *
 * rade_c (BSD-2-Clause, David Rowe) is used through dlopen/dlsym only.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <pthread.h>
#include <dlfcn.h>
#include <time.h>

#include "rade_tx.h"
#include "rade_eoo.h"

char rade_callsign[RADE_CALL_SIZE] = "";

// V2 text channel; written before the worker starts, then used by it only
static uint8_t text_bits[RADE_TEXT_BITS];
static int     text_on, text_idx;

#ifndef RTLD_DEEPBIND
#define RTLD_DEEPBIND 0
#endif

// ---- constants copied from rade_api.h (so no rade_c header is required) ----
typedef struct { float real; float imag; } RADE_COMP;
#define RADE_MODE_V2   0x10
#define RADE_VERBOSE_0 0x08

#define IQ_SCALE   0.5          // RADE_INT16_SCALE 16384 / 32768 (6 dB headroom)

// ---- filters ----
#define DEC_N      3            // 48k -> 16k
#define DEC_TAPS   97
#define DEC_RING   128          // power of 2 >= DEC_TAPS
#define UP_L       6            // 8k -> 48k
#define UP_PH      24           // taps per phase
#define UP_TAPS    (UP_L * UP_PH)

// ---- buffers (samples) ----
#define IN_CAP     16384        // 16 kHz input ring (about 1 s)
#define OUT_CAP    131072       // 48 kHz output ring (about 2.7 s)
#define MARGIN     1920         // 40 ms safety margin before the first frame
#define TAIL       4800         // 100 ms silence after the end-of-over frame
#define FRAME_16K  160          // speech samples per feature frame

// ---- library entry points ----
typedef struct {
  void  (*initialize)(void);
  void *(*open)(char *, int);
  void  (*close)(void *);
  int   (*n_features)(void *);
  int   (*n_tx_out)(void *);
  int   (*n_tx_eoo_out)(void *);
  int   (*tx)(void *, RADE_COMP *, float *);
  int   (*tx_eoo)(void *, RADE_COMP *);
  int   (*n_eoo_bits)(void *);
  void  (*set_eoo_bits)(void *, float *);
  void  (*set_data_symbol)(void *, float);
  int   (*rs_feature_size)(void);
  void *(*enc_new)(void);
  void  (*enc_free)(void *);
  void  (*enc_features)(void *, const int16_t *, float *);
} fn_t;

static fn_t  fn;
static void *h_rade = NULL, *h_speech = NULL;
static int   libs_ok = 0;

// ---- state, protected by m ----
static pthread_mutex_t m  = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  cv = PTHREAD_COND_INITIALIZER;
static pthread_t       thread;
static int             running = 0;
static int             finish_req = 0, finished = 0;

static float    in_ring[IN_CAP];
static unsigned in_rd, in_wr;
static float    out_ring[OUT_CAP];
static unsigned out_rd, out_wr;
static int      need_margin;

static double   dec_h[DEC_TAPS], up_h[UP_TAPS];
static double   dec_buf[DEC_RING];
static unsigned dec_idx;
static int      dec_phase;
static double   up_hist[UP_PH];          // worker only
static int      up_idx;                  // worker only

static void *rade = NULL, *enc = NULL;

// ---- diagnostics for one over, printed by rade_tx_stop(), protected by m ----
#define GAP_MIN    240          // 5 ms of exact zeros counts as a mic dropout
static unsigned long dg_calls, dg_underruns, dg_dry, dg_gaps, dg_gap_len, dg_zrun, dg_lost;
static int    dg_played, dg_is_dry, dg_had_signal;
static double dg_t0, dg_tlast, dg_maxpause, dg_maxcomp, dg_firstcomp, dg_peak;
static unsigned long dg_clip;

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return 1000.0 * ts.tv_sec + 1.0e-6 * ts.tv_nsec;
}

// ------------------------------------------------------------------------
static void set_err(char *err, int len, const char *fmt, const char *a) {
  if (err && len > 0) { snprintf(err, len, fmt, a ? a : ""); }
}

// windowed-sinc low pass (Hann), fc in cycles/sample, DC gain = gain
static void design_lp(double *h, int n, double fc, double gain) {
  double sum = 0.0, c = (n - 1) / 2.0;

  for (int i = 0; i < n; i++) {
    double t = i - c;
    double s = (t == 0.0) ? 2.0 * fc : sin(2.0 * M_PI * fc * t) / (M_PI * t);
    double w = 0.5 - 0.5 * cos(2.0 * M_PI * i / (n - 1));
    h[i] = s * w;
    sum += h[i];
  }

  for (int i = 0; i < n; i++) { h[i] *= gain / sum; }
}

#define SYM(var, name) do { \
    *(void **)(&fn.var) = dlsym(lib, name); \
    if (fn.var == NULL) { set_err(err, errlen, "symbol missing: %s", name); return -1; } \
  } while (0)

static int load_libs(char *err, int errlen) {
  if (libs_ok) { return 0; }

  char path[1024];
  const char *dir = getenv("RADE_DIR");

  if (dir == NULL || *dir == 0) {
    const char *home = getenv("HOME");
    snprintf(path, sizeof(path), "%s/rade_c/build", home ? home : ".");
    dir = path;
  }

  char p1[1100], p2[1100];
  snprintf(p1, sizeof(p1), "%s/src/librade.so", dir);
  snprintf(p2, sizeof(p2), "%s/librade_speech.so", dir);
  h_rade = dlopen(p1, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);

  if (h_rade == NULL) { set_err(err, errlen, "%s", dlerror()); return -1; }

  h_speech = dlopen(p2, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);

  if (h_speech == NULL) { set_err(err, errlen, "%s", dlerror()); return -1; }

  void *lib = h_rade;
  SYM(initialize, "rade_initialize");
  SYM(open, "rade_open");
  SYM(close, "rade_close");
  SYM(n_features, "rade_n_features_in_out");
  SYM(n_tx_out, "rade_n_tx_out");
  SYM(n_tx_eoo_out, "rade_n_tx_eoo_out");
  SYM(tx, "rade_tx");
  SYM(tx_eoo, "rade_tx_eoo");
  SYM(n_eoo_bits, "rade_n_eoo_bits");
  SYM(set_eoo_bits, "rade_tx_set_eoo_bits");
  SYM(set_data_symbol, "rade_tx_set_data_symbol");
  lib = h_speech;
  SYM(rs_feature_size, "rs_feature_size");
  SYM(enc_new, "rs_enc_new");
  SYM(enc_free, "rs_enc_free");
  SYM(enc_features, "rs_enc_features");
  fn.initialize();
  libs_ok = 1;
  return 0;
}

// ------------------------------------------------------------------------
// worker: put n modem samples (8 kHz, real part) as 48 kHz into the out ring
static void emit(const RADE_COMP *iq, int n) {
  for (int i = 0; i < n; i++) {
    double v = iq[i].real * IQ_SCALE;
    double up[UP_L];

    if (v >  1.0) { v =  1.0; }

    if (v < -1.0) { v = -1.0; }

    up_hist[up_idx] = v;

    for (int p = 0; p < UP_L; p++) {
      double y = 0.0;

      for (int k = 0; k < UP_PH; k++) {
        y += up_h[p + k * UP_L] * up_hist[(up_idx - k + UP_PH) % UP_PH];
      }

      up[p] = y;
    }

    up_idx = (up_idx + 1) % UP_PH;
    pthread_mutex_lock(&m);

    if (need_margin) {
      for (int k = 0; k < MARGIN; k++) { out_ring[out_wr++ % OUT_CAP] = 0.0f; }

      need_margin = 0;
    }

    for (int p = 0; p < UP_L; p++) { out_ring[out_wr++ % OUT_CAP] = (float)up[p]; }

    pthread_mutex_unlock(&m);
  }
}

// V1: put the callsign into the end-of-over frame.
// V2: has no such bits, the callsign goes into the aux data channel.
static void set_callsign(int version) {
  text_on = text_idx = 0;

  if (rade_callsign[0] == 0) { return; }

  if (version == 2) {
    if (rade_v2_text_encode(rade_callsign, text_bits) > 0) {
      text_on = 1;
      fprintf(stderr, "rade_tx: V2 text callsign '%s'\n", rade_callsign);
    }

    return;
  }

  int n = fn.n_eoo_bits(rade);
  float *syms = n > 0 ? (float *)calloc(n, sizeof(float)) : NULL;

  if (syms == NULL) { return; }

  if (rade_eoo_encode(rade_callsign, syms, n) > 0) {
    fn.set_eoo_bits(rade, syms);
    fprintf(stderr, "rade_tx: end-of-over callsign '%s'\n", rade_callsign);
  }

  free(syms);
}

static void *worker(void *arg) {
  (void)arg;
  int n_feat = fn.n_features(rade);
  int n_out  = fn.n_tx_out(rade);
  int n_eoo  = fn.n_tx_eoo_out(rade);
  int stride = fn.rs_feature_size();
  int frames = n_feat / stride;
  float     *feat = (float *)calloc(n_feat, sizeof(float));
  RADE_COMP *txb  = (RADE_COMP *)malloc(sizeof(RADE_COMP) * (n_out > n_eoo ? n_out : n_eoo));
  int16_t    pcm[FRAME_16K];
  int        idx = 0;
  double     comp = 0.0;

  if (!feat || !txb || frames < 1) { goto done; }

  for (;;) {
    int have;
    pthread_mutex_lock(&m);

    while (running && !finish_req && (int)(in_wr - in_rd) < FRAME_16K) {
      pthread_cond_wait(&cv, &m);
    }

    if (!running) { pthread_mutex_unlock(&m); break; }

    have = (int)(in_wr - in_rd);

    if (have > FRAME_16K) { have = FRAME_16K; }

    for (int i = 0; i < FRAME_16K; i++) {
      float v = (i < have) ? in_ring[(in_rd + i) % IN_CAP] * 32768.0f : 0.0f;

      if (v >  32767.0f) { v =  32767.0f; }

      if (v < -32767.0f) { v = -32767.0f; }

      pcm[i] = (int16_t)lrintf(v);
    }

    in_rd += have;
    pthread_mutex_unlock(&m);

    if (have > 0) {
      double t = now_ms();
      fn.enc_features(enc, pcm, &feat[idx * stride]);
      comp += now_ms() - t;
      idx++;
    }

    if (idx >= frames) {
      double t = now_ms();

      if (text_on) {                         // one bit per modem frame
        fn.set_data_symbol(rade, text_bits[text_idx] ? -1.0f : 1.0f);
        text_idx = (text_idx + 1) % RADE_TEXT_BITS;
      }

      int n = fn.tx(rade, txb, feat);
      comp += now_ms() - t;
      pthread_mutex_lock(&m);

      if (dg_firstcomp == 0.0) {
        dg_firstcomp = comp;                 // includes cold start
      } else if (comp > dg_maxcomp) {
        dg_maxcomp = comp;
      }

      pthread_mutex_unlock(&m);
      comp = 0.0;
      emit(txb, n);
      idx = 0;
    }

    pthread_mutex_lock(&m);
    int last = finish_req && in_wr == in_rd;
    pthread_mutex_unlock(&m);

    if (last) { break; }
  }

  pthread_mutex_lock(&m);
  int eoo = running && finish_req;
  pthread_mutex_unlock(&m);

  if (eoo) {
    if (idx > 0) {                         // zero-pad the last modem frame
      memset(&feat[idx * stride], 0, sizeof(float) * (n_feat - idx * stride));
      emit(txb, fn.tx(rade, txb, feat));
    }

    emit(txb, fn.tx_eoo(rade, txb));
  }

done:
  pthread_mutex_lock(&m);

  for (int k = 0; k < TAIL; k++) { out_ring[out_wr++ % OUT_CAP] = 0.0f; }

  finished = 1;
  pthread_mutex_unlock(&m);
  free(feat);
  free(txb);
  return NULL;
}

// ------------------------------------------------------------------------
int rade_tx_start(int version, char *err, int errlen) {
  if (running) { rade_tx_stop(); }

  if (load_libs(err, errlen) != 0) { return -1; }

  rade = fn.open("", RADE_VERBOSE_0 | (version == 2 ? RADE_MODE_V2 : 0));

  if (rade == NULL) { set_err(err, errlen, "%s", "rade_open failed"); return -1; }

  enc = fn.enc_new();

  if (enc == NULL) {
    fn.close(rade); rade = NULL;
    set_err(err, errlen, "%s", "rs_enc_new failed");
    return -1;
  }

  design_lp(dec_h, DEC_TAPS, 7000.0 / 48000.0, 1.0);
  design_lp(up_h, UP_TAPS, 3600.0 / 48000.0, (double)UP_L);
  memset(up_hist, 0, sizeof(up_hist));
  up_idx = 0;
  pthread_mutex_lock(&m);
  memset(dec_buf, 0, sizeof(dec_buf));
  dec_idx = 0; dec_phase = 0;
  in_rd = in_wr = out_rd = out_wr = 0;
  need_margin = 1;
  finish_req = finished = 0;
  dg_calls = dg_underruns = dg_dry = dg_gaps = dg_gap_len = dg_zrun = dg_lost = 0;
  dg_played = dg_is_dry = dg_had_signal = 0;
  dg_t0 = dg_tlast = dg_maxpause = dg_maxcomp = dg_firstcomp = dg_peak = 0.0;
  dg_clip = 0;
  running = 1;
  pthread_mutex_unlock(&m);

  set_callsign(version);

  if (pthread_create(&thread, NULL, worker, NULL) != 0) {
    pthread_mutex_lock(&m);
    running = 0;
    pthread_mutex_unlock(&m);
    fn.enc_free(enc); enc = NULL;
    fn.close(rade); rade = NULL;
    set_err(err, errlen, "%s", "pthread_create failed");
    return -1;
  }

  return 0;
}

void rade_tx_stop(void) {
  pthread_mutex_lock(&m);

  if (!running) { pthread_mutex_unlock(&m); return; }

  running = 0;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&m);
  pthread_join(thread, NULL);

  if (dg_calls > 1) {
    double dur = (dg_tlast - dg_t0) / 1000.0;
    fprintf(stderr, "rade_tx: %.1f s, underruns %lu (%lu ms), mic dropouts %lu (%lu ms), input lost %lu, "
            "compute first %.1f ms / max %.1f ms, max pause %.1f ms, rate %.0f Hz, mic peak %.0f %%, clipped %lu\n",
            dur, dg_underruns, dg_dry / 48, dg_gaps, dg_gap_len / 48, dg_lost,
            dg_firstcomp, dg_maxcomp, dg_maxpause, dur > 0.0 ? (dg_calls - 1) / dur : 0.0, 100.0 * dg_peak, dg_clip);
  }

  fn.enc_free(enc); enc = NULL;
  fn.close(rade); rade = NULL;
}

double rade_tx_sample(double mic) {
  double s = 0.0;
  pthread_mutex_lock(&m);

  if (running) {
    if (!finish_req) {
      double t = now_ms();

      if (dg_calls++ == 0) {
        dg_t0 = t;
      } else if (t - dg_tlast > dg_maxpause) {
        dg_maxpause = t - dg_tlast;
      }

      dg_tlast = t;

      if (fabs(mic) > dg_peak) { dg_peak = fabs(mic); }

      if (fabs(mic) >= 1.0) { dg_clip++; }      // clipped at the encoder input

      if (mic == 0.0) {
        dg_zrun++;
      } else {
        if (dg_had_signal && dg_zrun >= GAP_MIN) { dg_gaps++; dg_gap_len += dg_zrun; }

        dg_zrun = 0;
        dg_had_signal = 1;
      }

      dec_buf[dec_idx & (DEC_RING - 1)] = mic;
      dec_idx++;

      if (++dec_phase == DEC_N) {
        dec_phase = 0;
        double y = 0.0;

        for (int k = 0; k < DEC_TAPS; k++) {
          y += dec_h[k] * dec_buf[(dec_idx - 1 - k) & (DEC_RING - 1)];
        }

        if ((int)(in_wr - in_rd) < IN_CAP) {
          in_ring[in_wr++ % IN_CAP] = (float)y;
        } else {
          dg_lost++;
        }

        if ((int)(in_wr - in_rd) >= FRAME_16K) { pthread_cond_signal(&cv); }
      }
    }

    if (out_rd != out_wr) {
      s = out_ring[out_rd++ % OUT_CAP];
      dg_played = 1;
      dg_is_dry = 0;
    } else if (!finish_req) {
      if (dg_played) {
        if (!dg_is_dry) { dg_underruns++; dg_is_dry = 1; }

        dg_dry++;
      }

      need_margin = 1;                      // ran dry: rebuild the margin
    }
  }

  pthread_mutex_unlock(&m);
  return s;
}

void rade_tx_finish(void) {
  pthread_mutex_lock(&m);

  if (running) {
    finish_req = 1;
    pthread_cond_broadcast(&cv);
  }

  pthread_mutex_unlock(&m);
}

int rade_tx_drained(void) {
  pthread_mutex_lock(&m);
  int d = !running || (finished && out_rd == out_wr);
  pthread_mutex_unlock(&m);
  return d;
}
