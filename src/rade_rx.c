// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * rade_rx.c  --  RADE (FreeDV) receive path for piHPSDR   (see rade_rx.h)
 *
 * Signal flow:
 *   48 kHz audio --FIR/6--> 8 kHz --rade_rx()--> features --FARGAN--> 16 kHz
 *   --FIR*3--> 48 kHz --> jitter buffer --> receiver output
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

#include "rade_rx.h"
#include "rade_text_rx.h"

#ifndef RTLD_DEEPBIND
#define RTLD_DEEPBIND 0
#endif

// ---- constants copied from rade_api.h (so no rade_c header is required) ----
typedef struct { float real; float imag; } RADE_COMP;
#define RADE_MODE_V2   0x10
#define RADE_VERBOSE_0 0x08

// real-only input: int16 * 2/16384 ; audio of +-1.0 is int16/32768  =>  x4
#define REAL_SCALE     4.0

// ---- filters ----
#define DEC_N     6            // 48k -> 8k
#define DEC_TAPS  121
#define DEC_RING  128          // power of 2 >= DEC_TAPS
#define UP_L      3            // 16k -> 48k
#define UP_PH     24           // taps per phase
#define UP_TAPS   (UP_L * UP_PH)

// ---- buffers (samples) ----
#define IN_CAP    16384        // 8 kHz input ring (about 2 s)
#define OUT_CAP   65536        // 48 kHz output ring
#define PREFILL   4800         // 100 ms before playback starts
#define MAXFILL   14400        // 300 ms: drop beyond this
#define NOFEAT_RESET 4000      // 8 kHz samples without features -> FARGAN reset

// ---- library entry points ----
typedef struct {
  void  (*initialize)(void);
  void *(*open)(char *, int);
  void  (*close)(void *);
  int   (*nin_max)(void *);
  int   (*nin)(void *);
  int   (*n_features)(void *);
  int   (*n_eoo_bits)(void *);
  int   (*rx)(void *, float *, int *, float *, RADE_COMP *);
  int   (*sync)(void *);
  float (*freq_offset)(void *);
  float (*snr)(void *);
  int   (*mistune)(void *);          // optional
  float (*clock_ppm)(void *);        // optional
  int   (*rs_frame_size)(void);
  int   (*rs_feature_size)(void);
  void *(*rs_new)(void);
  void  (*rs_free)(void *);
  void  (*rs_reset)(void *);
  int   (*rs_synth)(void *, const float *, int16_t *);
  float (*data_symbol)(void *);      // optional, V2
} fn_t;

static fn_t  fn;
static void *h_rade = NULL, *h_speech = NULL;
static int   libs_ok = 0;

// ---- state ----
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;   // open/close vs process
static pthread_mutex_t m       = PTHREAD_MUTEX_INITIALIZER;   // rings
static pthread_cond_t  cv      = PTHREAD_COND_INITIALIZER;
static pthread_t       thread;

static volatile int active = 0;
static volatile int running = 0;
static int          version = 1;
static void        *rade = NULL, *speech = NULL;

static float  in_ring[IN_CAP];
static unsigned in_rd, in_wr;
static float  out_ring[OUT_CAP];
static unsigned out_rd, out_wr;
static int    playing;
static volatile int reset_req;   // worker: reset FARGAN before next speech

static double dec_h[DEC_TAPS], up_h[UP_TAPS];
static double dec_buf[DEC_RING];
static unsigned dec_idx;
static int    dec_phase;

static volatile int   st_sync, st_mistune;
static volatile float st_snr, st_foff, st_ppm;
static unsigned long  st_underruns, st_dropped, st_frames;

// callsign heard, protected by m; kept until the next one
static char          st_call[RADE_CALL_RX_SIZE];
static unsigned long st_calls;
static float         st_call_snr;
static int           st_call_version;
static rade_v2_rx_t  v2text;          // worker only

static void heard(const char *call) {
  pthread_mutex_lock(&m);
  snprintf(st_call, sizeof(st_call), "%s", call);
  st_calls++;
  st_call_snr = st_snr;
  st_call_version = version;
  pthread_mutex_unlock(&m);
  fprintf(stderr, "rade_rx: heard '%s' (V%d, SNR %.0f dB)\n", call, version, st_snr);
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

#define SYM(var, name, req) do { \
    *(void **)(&fn.var) = dlsym(lib, name); \
    if ((req) && fn.var == NULL) { set_err(err, errlen, "symbol missing: %s", name); return -1; } \
  } while (0)

static int load_libs(const char *libdir, char *err, int errlen) {
  if (libs_ok) { return 0; }

  char path[1024];
  const char *dir = libdir;

  if (dir == NULL || *dir == 0) { dir = getenv("RADE_DIR"); }

  if (dir == NULL || *dir == 0) {
    const char *home = getenv("HOME");
    snprintf(path, sizeof(path), "%s/rade_c/build", home ? home : ".");
    dir = path;
  }

  char p1[1100], p2[1100];
  snprintf(p1, sizeof(p1), "%s/src/librade.so", dir);
  snprintf(p2, sizeof(p2), "%s/librade_speech.so", dir);
  // DEEPBIND: both libraries contain their own static copy of Opus; keep it
  // away from the system libopus used by the rest of the program.
  h_rade = dlopen(p1, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);

  if (h_rade == NULL) { set_err(err, errlen, "%s", dlerror()); return -1; }

  h_speech = dlopen(p2, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);

  if (h_speech == NULL) { set_err(err, errlen, "%s", dlerror()); return -1; }

  void *lib = h_rade;
  SYM(initialize, "rade_initialize", 1);
  SYM(open, "rade_open", 1);
  SYM(close, "rade_close", 1);
  SYM(nin_max, "rade_nin_max", 1);
  SYM(nin, "rade_nin", 1);
  SYM(n_features, "rade_n_features_in_out", 1);
  SYM(n_eoo_bits, "rade_n_eoo_bits", 1);
  SYM(rx, "rade_rx", 1);
  SYM(sync, "rade_sync", 1);
  SYM(freq_offset, "rade_freq_offset", 1);
  SYM(snr, "rade_snrdB_3k_est", 1);
  SYM(mistune, "rade_mistune", 0);
  SYM(clock_ppm, "rade_clock_offset_ppm", 0);
  SYM(data_symbol, "rade_rx_get_data_symbol", 0);
  lib = h_speech;
  SYM(rs_frame_size, "rs_frame_size", 1);
  SYM(rs_feature_size, "rs_feature_size", 1);
  SYM(rs_new, "rs_new", 1);
  SYM(rs_free, "rs_free", 1);
  SYM(rs_reset, "rs_reset", 1);
  SYM(rs_synth, "rs_synth", 1);
  fn.initialize();
  libs_ok = 1;
  return 0;
}

// ------------------------------------------------------------------------
// worker thread: 8 kHz in ring -> rade_rx -> FARGAN -> 48 kHz out ring
static void *worker(void *arg) {
  (void)arg;
  int nin_max = fn.nin_max(rade);
  int n_feat  = fn.n_features(rade);
  int n_eoo   = fn.n_eoo_bits(rade);
  int stride  = fn.rs_feature_size();
  int fsz     = fn.rs_frame_size();
  RADE_COMP *rxb  = (RADE_COMP *)malloc(sizeof(RADE_COMP) * nin_max);
  float     *feat = (float *)malloc(sizeof(float) * (n_feat > stride ? n_feat : stride));
  float     *eoo  = n_eoo > 0 ? (float *)malloc(sizeof(float) * n_eoo) : NULL;
  int16_t   *pcm  = (int16_t *)malloc(sizeof(int16_t) * fsz);
  float     *up   = (float *)malloc(sizeof(float) * fsz * UP_L);
  double     uhist[UP_PH];
  int        uidx = 0, silent = 0, need_reset = 0;
  memset(uhist, 0, sizeof(uhist));
  rade_v2_text_reset(&v2text);

  if (!rxb || !feat || !pcm || !up || (n_eoo > 0 && !eoo)) {
    running = 0;
    goto done;
  }

  while (running) {
    int nin = fn.nin(rade);

    pthread_mutex_lock(&m);

    while (running && (int)(in_wr - in_rd) < nin) {
      pthread_cond_wait(&cv, &m);
    }

    if (!running) { pthread_mutex_unlock(&m); break; }

    for (int i = 0; i < nin; i++) {
      rxb[i].real = in_ring[(in_rd + i) % IN_CAP];
      rxb[i].imag = 0.0f;
    }

    in_rd += nin;
    pthread_mutex_unlock(&m);
    int has_eoo = 0;
    int n_out = fn.rx(rade, feat, &has_eoo, eoo, rxb);
    st_sync = fn.sync(rade);

    if (st_sync) {
      st_snr = fn.snr(rade);
      st_foff = fn.freq_offset(rade);
    }

    if (fn.mistune) { st_mistune = fn.mistune(rade); }

    if (fn.clock_ppm) { st_ppm = fn.clock_ppm(rade); }

    char call[RADE_CALL_RX_SIZE];

    if (version == 1 && has_eoo && eoo != NULL) {
      if (rade_v1_text_decode(eoo, n_eoo, call)) { heard(call); }
    }

    if (version == 2 && fn.data_symbol != NULL) {
      if (!st_sync) {
        if (v2text.count != 0) { rade_v2_text_reset(&v2text); }
      } else if (n_out > 0) {
        if (rade_v2_text_symbol(&v2text, fn.data_symbol(rade), call)) { heard(call); }
      }
    }

    if (n_out <= 0) {
      silent += nin;

      if (silent > NOFEAT_RESET) { need_reset = 1; }

      continue;
    }

    silent = 0;

    if (reset_req) { reset_req = 0; need_reset = 1; }

    if (need_reset) { fn.rs_reset(speech); need_reset = 0; }

    int frames = n_out / stride;

    for (int f = 0; f < frames; f++) {
      if (fn.rs_synth(speech, &feat[f * stride], pcm) <= 0) { continue; }  // warm-up

      for (int i = 0; i < fsz; i++) {          // 16 kHz -> 48 kHz
        uhist[uidx] = pcm[i] / 32768.0;

        for (int p = 0; p < UP_L; p++) {
          double y = 0.0;

          for (int k = 0; k < UP_PH; k++) {
            y += up_h[p + k * UP_L] * uhist[(uidx - k + UP_PH) % UP_PH];
          }

          up[i * UP_L + p] = (float)y;
        }

        uidx = (uidx + 1) % UP_PH;
      }

      pthread_mutex_lock(&m);

      for (int i = 0; i < fsz * UP_L; i++) {
        out_ring[out_wr++ % OUT_CAP] = up[i];
      }

      st_frames++;
      pthread_mutex_unlock(&m);
    }
  }

done:
  free(rxb); free(feat); free(eoo); free(pcm); free(up);
  return NULL;
}

// ------------------------------------------------------------------------
int rade_rx_open(int ver, const char *libdir, char *err, int errlen) {
  pthread_mutex_lock(&io_lock);

  if (active) {
    pthread_mutex_unlock(&io_lock);
    set_err(err, errlen, "%s", "already open");
    return -1;
  }

  if (ver != 1 && ver != 2) {
    pthread_mutex_unlock(&io_lock);
    set_err(err, errlen, "%s", "version must be 1 or 2");
    return -1;
  }

  if (load_libs(libdir, err, errlen) != 0) {
    pthread_mutex_unlock(&io_lock);
    return -1;
  }

  rade = fn.open("", RADE_VERBOSE_0 | (ver == 2 ? RADE_MODE_V2 : 0));

  if (rade == NULL) {
    pthread_mutex_unlock(&io_lock);
    set_err(err, errlen, "%s", "rade_open failed");
    return -1;
  }

  speech = fn.rs_new();

  if (speech == NULL) {
    fn.close(rade); rade = NULL;
    pthread_mutex_unlock(&io_lock);
    set_err(err, errlen, "%s", "rs_new failed");
    return -1;
  }

  version = ver;
  design_lp(dec_h, DEC_TAPS, 3000.0 / 48000.0, 1.0);
  design_lp(up_h, UP_TAPS, 7500.0 / 48000.0, (double)UP_L);
  memset(dec_buf, 0, sizeof(dec_buf));
  dec_idx = 0; dec_phase = 0;
  in_rd = in_wr = out_rd = out_wr = 0;
  playing = 0;
  st_sync = st_mistune = 0;
  st_snr = st_foff = st_ppm = 0.0f;
  st_underruns = st_dropped = st_frames = 0;
  running = 1;

  if (pthread_create(&thread, NULL, worker, NULL) != 0) {
    running = 0;
    fn.rs_free(speech); speech = NULL;
    fn.close(rade); rade = NULL;
    pthread_mutex_unlock(&io_lock);
    set_err(err, errlen, "%s", "pthread_create failed");
    return -1;
  }

  active = 1;
  pthread_mutex_unlock(&io_lock);
  return 0;
}

void rade_rx_close(void) {
  pthread_mutex_lock(&io_lock);

  if (!active) { pthread_mutex_unlock(&io_lock); return; }

  active = 0;
  pthread_mutex_lock(&m);
  running = 0;
  pthread_cond_broadcast(&cv);
  pthread_mutex_unlock(&m);
  pthread_join(thread, NULL);
  fn.rs_free(speech); speech = NULL;
  fn.close(rade); rade = NULL;
  pthread_mutex_unlock(&io_lock);
}

int rade_rx_is_active(void) {
  return active;
}

int rade_rx_process(double *stereo, int n, double in_gain, double out_gain) {
  if (!active) { return 0; }

  pthread_mutex_lock(&io_lock);

  if (!active) { pthread_mutex_unlock(&io_lock); return 0; }

  // 1) decimate 48 kHz -> 8 kHz
  float tmp[IN_CAP / 4];
  int   nt = 0;
  double g = in_gain * REAL_SCALE;

  for (int i = 0; i < n; i++) {
    dec_buf[dec_idx & (DEC_RING - 1)] = stereo[2 * i] * g;
    dec_idx++;

    if (++dec_phase == DEC_N) {
      dec_phase = 0;
      double y = 0.0;

      for (int k = 0; k < DEC_TAPS; k++) {
        y += dec_h[k] * dec_buf[(dec_idx - 1 - k) & (DEC_RING - 1)];
      }

      if (nt < (int)(sizeof(tmp) / sizeof(tmp[0]))) { tmp[nt++] = (float)y; }
    }
  }

  pthread_mutex_lock(&m);

  if ((int)(in_wr - in_rd) + nt > IN_CAP) {
    st_dropped += nt;                       // decoder too slow, drop this block
  } else {
    for (int i = 0; i < nt; i++) { in_ring[in_wr++ % IN_CAP] = tmp[i]; }

    pthread_cond_signal(&cv);
  }

  // 2) take speech from the jitter buffer
  int fill = (int)(out_wr - out_rd);

  if (!playing && fill >= PREFILL) { playing = 1; }

  if (playing && fill < n) { st_underruns++; playing = 0; }

  if (playing && fill > MAXFILL) {          // drift: skip the oldest speech
    out_rd = out_wr - PREFILL - n;
    fill = PREFILL + n;
  }

  if (playing) {
    for (int i = 0; i < n; i++) {
      double s = out_ring[out_rd++ % OUT_CAP] * out_gain;
      stereo[2 * i] = s;
      stereo[2 * i + 1] = s;
    }
  } else {
    memset(stereo, 0, sizeof(double) * 2 * n);
  }

  pthread_mutex_unlock(&m);
  pthread_mutex_unlock(&io_lock);
  return 1;
}

// forget buffered audio (e.g. when the receiver comes back into DIGU/DIGL)
void rade_rx_flush(void) {
  pthread_mutex_lock(&io_lock);

  if (active) {
    pthread_mutex_lock(&m);
    in_rd = in_wr;
    out_rd = out_wr;
    playing = 0;
    reset_req = 1;
    pthread_mutex_unlock(&m);
    memset(dec_buf, 0, sizeof(dec_buf));
  }

  pthread_mutex_unlock(&io_lock);
}

void rade_rx_get_status(rade_rx_status_t *st) {
  memset(st, 0, sizeof(*st));
  st->active = active;
  st->version = version;
  st->sync = st_sync;
  st->mistune = st_mistune;
  st->snr_db = st_snr;
  st->freq_offset = st_foff;
  st->clock_ppm = st_ppm;
  st->fill_ms = (int)((out_wr - out_rd) / 48);
  st->underruns = st_underruns;
  st->dropped = st_dropped;
  st->frames_out = st_frames;
  pthread_mutex_lock(&m);
  snprintf(st->callsign, sizeof(st->callsign), "%s", st_call);
  st->call_count = st_calls;
  st->call_snr = st_call_snr;
  st->call_version = st_call_version;
  pthread_mutex_unlock(&m);
}
