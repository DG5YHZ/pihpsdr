// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/* Kanalliste (CHIRP-CSV) und Ablagen-Tabelle fuer FM-Relais.
 *
 * - kanaele.csv : Kanalliste im CHIRP-Format (Import/Export/Editieren)
 * - ablagen.csv : Ablage pro Frequenzbereich fuer die "Auto-Ablage"
 *
 * Beide Dateien liegen im Arbeitsverzeichnis von piHPSDR (neben *.props).
 */
#ifndef _CHANNELS_H_
#define _CHANNELS_H_

#include <gtk/gtk.h>

#define CHAN_MAX      1000
#define CHAN_NAME_LEN 24
#define ABL_MAX       64

enum {
  CHAN_DUP_SIMPLEX = 0,
  CHAN_DUP_PLUS,
  CHAN_DUP_MINUS,
  CHAN_DUP_SPLIT        // offset = absolute TX frequency
};

enum {
  CHAN_TONE_NONE = 0,
  CHAN_TONE_TONE,       // CTCSS only on TX
  CHAN_TONE_TSQL        // CHIRP "TSQL": TX tone = cToneFreq (RX decode not supported)
};

enum {
  CHAN_NFM = 0,
  CHAN_FM,
  CHAN_AM
};

typedef struct _fmchan {
  char      name[CHAN_NAME_LEN];
  long long freq;       // RX frequency in Hz (= repeater output)
  int       duplex;
  long long offset;     // Hz (magnitude); for CHAN_DUP_SPLIT: TX frequency in Hz
  int       tone_mode;
  double    rtone;      // Hz
  double    ctone;      // Hz
  int       mode;       // CHAN_NFM (FMN, 2.5k dev), CHAN_FM (FMN, 5k dev), CHAN_AM
  int       step;       // Hz, 0 = unchanged
} FMCHAN;

typedef struct _ablage {
  char      name[16];
  long long fmin;       // Hz, RX frequency range
  long long fmax;
  long long offset;     // Hz, signed: TX = RX + offset
} ABLAGE;

extern int     auto_ablage;       // checkbox in TX menu (stored in props)
extern FMCHAN  fmchan[CHAN_MAX];
extern int     fmchan_count;
extern ABLAGE  ablage[ABL_MAX];
extern int     ablage_count;

// load files if not yet done (called implicitly)
extern void   chan_ensure_loaded(void);
extern int    chan_save(void);
extern int    chan_import(const char *path, int append);
extern int    chan_export(const char *path);
extern void   chan_reload_ablagen(void);

extern int    chan_add_current(void);
extern void   chan_delete(int index);
extern long long chan_signed_offset(const FMCHAN *c);
extern int    chan_ctcss_index(double hz);
extern const char *chan_mode_string(int mode);
extern void   chan_set_dirty(void);    // invalidates auto-offset cache

// Recall channel #index into the active VFO (and the TX VFO via split)
extern void   chan_recall(int index);

// Auto offset (Hz, signed, TX = RX + offset) for the current TX VFO.
// Returns 0 if disabled, split active, not FM/FMN or no match.
// Thread-safe, cheap (cached).
extern long long chan_tx_offset(void);

// Channel mode: the VFO encoder jumps through the channel list, no free tuning.
extern int    chan_mode;          // property "chan_mode"
extern int    chan_last_freq;     // property "chan_last" (Hz of the last recalled channel)
extern void   chan_mode_set(int on);
extern void   chan_jump_async(int steps);   // +/- n valid channels (wraps), any thread
// Name of the channel matching the active VFO (channel mode only); 1 = found
extern int    chan_display_name(char *buf, size_t len);

// Menu
extern void   channels_menu(GtkWidget *parent);
extern int    channels_menu_is_open(void);
extern void   channels_menu_scroll(int steps);   // thread-safe, from encoder

#endif
