/*
 * rade_speech.c  --  tiny FARGAN wrapper for the piHPSDR RADE integration
 *
 * Built into its own shared library (librade_speech.so) together with the
 * static libopus.a of rade_c. All Opus symbols are hidden, only the rs_*
 * functions below are exported, so there is no clash with the system libopus
 * that piHPSDR links itself.
 *
 * Mirrors the FARGAN handling of rade_rx_wav.c (rade_c, BSD-2-Clause):
 *   - the first 5 feature frames are only used for fargan_cont() (warm-up)
 *   - afterwards each feature frame yields 160 samples @ 16 kHz
 */

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "rade_api.h"
#include "rade_dsp.h"
#include "fargan.h"
#include "lpcnet.h"
#include "arch.h"
#include "cpu_support.h"

#define RS_EXPORT __attribute__((visibility("default")))

_Static_assert(RADE_NB_TOTAL_FEATURES == NB_TOTAL_FEATURES,
               "feature frame size mismatch between rade and lpcnet");

typedef struct {
  FARGANState fargan;
  int         ready;
  int         cont_frames;
  float       cont_buf[5 * NB_TOTAL_FEATURES];
} rs_t;

RS_EXPORT int rs_frame_size(void) {
  return LPCNET_FRAME_SIZE;      // speech samples per feature frame (16 kHz)
}

RS_EXPORT int rs_feature_size(void) {
  return NB_TOTAL_FEATURES;      // floats per feature frame
}

RS_EXPORT void *rs_new(void) {
  rs_t *s = (rs_t *)calloc(1, sizeof(rs_t));

  if (s == NULL) {
    return NULL;
  }

  fargan_init(&s->fargan);
  return s;
}

RS_EXPORT void rs_free(void *p) {
  free(p);
}

// forget all state (call when the receiver lost sync and gets a new signal)
RS_EXPORT void rs_reset(void *p) {
  rs_t *s = (rs_t *)p;
  memset(s, 0, sizeof(*s));
  fargan_init(&s->fargan);
}

// Feed one feature frame (NB_TOTAL_FEATURES floats).
// Returns 0 during warm-up (no samples), else LPCNET_FRAME_SIZE (160) and
// writes that many 16-bit samples to pcm.
RS_EXPORT int rs_synth(void *p, const float *feat, int16_t *pcm) {
  rs_t *s = (rs_t *)p;

  if (!s->ready) {
    memcpy(&s->cont_buf[s->cont_frames * NB_TOTAL_FEATURES], feat,
           NB_TOTAL_FEATURES * sizeof(float));

    if (++s->cont_frames >= 5) {
      float packed[5 * NB_FEATURES];
      float zeros[FARGAN_CONT_SAMPLES];

      for (int i = 0; i < 5; i++) {
        memcpy(&packed[i * NB_FEATURES], &s->cont_buf[i * NB_TOTAL_FEATURES],
               NB_FEATURES * sizeof(float));
      }

      memset(zeros, 0, sizeof(zeros));
      fargan_cont(&s->fargan, zeros, packed);
      s->ready = 1;
    }

    return 0;
  }

  float fpcm[LPCNET_FRAME_SIZE];
  fargan_synthesize(&s->fargan, fpcm, (float *)feat);

  for (int i = 0; i < LPCNET_FRAME_SIZE; i++) {
    float v = fpcm[i] * 32768.0f;

    if (v >  32767.0f) { v =  32767.0f; }

    if (v < -32767.0f) { v = -32767.0f; }

    pcm[i] = (int16_t)floor(0.5 + (double)v);
  }

  return LPCNET_FRAME_SIZE;
}

// ---- transmit side: speech -> feature frames (LPCNet encoder) ----
typedef struct {
  LPCNetEncState *net;
  int             arch;
} rs_enc_t;

RS_EXPORT void *rs_enc_new(void) {
  rs_enc_t *e = (rs_enc_t *)calloc(1, sizeof(rs_enc_t));

  if (e == NULL) {
    return NULL;
  }

  e->arch = opus_select_arch();
  e->net = lpcnet_encoder_create();

  if (e->net == NULL) {
    free(e);
    return NULL;
  }

  return e;
}

RS_EXPORT void rs_enc_free(void *p) {
  rs_enc_t *e = (rs_enc_t *)p;
  lpcnet_encoder_destroy(e->net);
  free(e);
}

// LPCNET_FRAME_SIZE samples (16 kHz) -> NB_TOTAL_FEATURES floats
RS_EXPORT void rs_enc_features(void *p, const int16_t *pcm, float *feat) {
  rs_enc_t *e = (rs_enc_t *)p;
  lpcnet_compute_single_frame_features(e->net, (opus_int16 *)pcm, feat, e->arch);
}
