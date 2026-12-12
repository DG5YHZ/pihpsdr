// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * rade_rx.h  --  RADE (FreeDV) receive path for piHPSDR
 *
 * Takes the demodulated SSB audio of a receiver (48 kHz), feeds it to the
 * RADE decoder (rade_c, loaded at run time with dlopen) and returns decoded
 * speech at 48 kHz.  No rade_c headers or libraries are needed at build time.
 *
 * Threading: rade_rx_process() is called from the receiver thread, the
 * decoder itself runs in an own worker thread.  rade_rx_open()/_close() are
 * called from the GUI thread.
 */

#ifndef RADE_RX_H
#define RADE_RX_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
  int           active;       // module open and running
  int           version;      // 1 or 2
  int           sync;         // receiver in sync
  int           mistune;      // V2: +1 audio too high, -1 too low, 0 none
  float         snr_db;       // SNR estimate (3 kHz), valid if sync
  float         freq_offset;  // Hz, valid if sync
  float         clock_ppm;    // V2: sample clock offset
  int           fill_ms;      // speech buffered for output
  unsigned long underruns;    // output buffer ran dry
  unsigned long dropped;      // input samples dropped (decoder too slow)
  unsigned long frames_out;   // speech frames (10 ms) produced
  char          callsign[33]; // last callsign heard, empty = none yet
  unsigned long call_count;   // counts the decoded callsigns
  float         call_snr;     // SNR at the time of that decode
  int           call_version; // 1 or 2
} rade_rx_status_t;

// version = 1 or 2.  libdir = directory of the rade_c build (containing
// src/librade.so and librade_speech.so), NULL = $RADE_DIR or ~/rade_c/build.
// Returns 0 on success, else -1 and a text in err.
int  rade_rx_open(int version, const char *libdir, char *err, int errlen);
void rade_rx_close(void);
int  rade_rx_is_active(void);

// In-place on an interleaved stereo buffer of n frames (left = input).
// in_gain  : factor that brings the audio back to its level before the
//            volume control (1.0 = unchanged); 1.0 corresponds to +-1.0 full scale.
// out_gain : factor applied to the decoded speech.
// Returns 1 if the buffer was replaced (RADE active), 0 if untouched.
int  rade_rx_process(double *stereo, int n, double in_gain, double out_gain);

// drop buffered audio and restart the speech synthesizer
void rade_rx_flush(void);

void rade_rx_get_status(rade_rx_status_t *st);

#ifdef __cplusplus
}
#endif

#endif
