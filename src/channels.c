// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/* Kanalliste (CHIRP-CSV) und Ablagen-Tabelle fuer FM-Relais.
 * Siehe channels.h
 */
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>

#include "band.h"
#include "bandstack.h"
#include "channels.h"
#include "ext.h"
#include "filter.h"
#include "message.h"
#include "mode.h"
#include "profiles.h"
#include "radio.h"
#include "receiver.h"
#include "transmitter.h"
#include "vfo.h"

#define CHAN_FILE "kanaele.csv"
#define ABL_FILE  "ablagen.csv"

int     auto_ablage = 0;
FMCHAN  fmchan[CHAN_MAX];
int     fmchan_count = 0;
ABLAGE  ablage[ABL_MAX];
int     ablage_count = 0;

int     chan_mode = 0;
int     chan_last_freq = 0;
static int chan_cur = -1;            // index of the last recalled channel

static GMutex chan_mutex;
static int    chan_loaded = 0;
static int    chan_gen = 1;          // incremented whenever tables change
static int    cache_gen = 0;
static long long cache_f = -1;
static long long cache_off = 0;

//
// ---------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------
//
const char *chan_mode_string(int mode) {
  switch (mode) {
  case CHAN_FM: return "FM";
  case CHAN_AM: return "AM";
  default:      return "NFM";
  }
}

static int chan_mode_from_string(const char *s) {
  if (!strcasecmp(s, "FM"))  { return CHAN_FM; }
  if (!strcasecmp(s, "AM") || !strcasecmp(s, "NAM")) { return CHAN_AM; }
  return CHAN_NFM;                      // NFM and everything unknown
}

int chan_ctcss_index(double hz) {
  int best = 0;
  double bestd = 1.0E9;
  for (int i = 0; i < CTCSS_FREQUENCIES; i++) {
    double d = fabs(ctcss_frequencies[i] - hz);
    if (d < bestd) { bestd = d; best = i; }
  }
  if (bestd > 0.3) {
    t_print("%s: CTCSS %.1f Hz not in table, using %.1f Hz\n", __func__, hz, ctcss_frequencies[best]);
  }
  return best;
}

long long chan_signed_offset(const FMCHAN *c) {
  switch (c->duplex) {
  case CHAN_DUP_PLUS:  return  c->offset;
  case CHAN_DUP_MINUS: return -c->offset;
  case CHAN_DUP_SPLIT: return  c->offset - c->freq;
  default:             return 0;
  }
}

void chan_set_dirty(void) {
  chan_gen++;
}

static long long mhz_to_hz(const char *s) {
  return (long long) llround(atof(s) * 1.0E6);
}

//
// Split one CSV line into fields (handles "quoted,fields"). Modifies line.
// Returns number of fields.
//
static int csv_split(char *line, char **field, int maxf) {
  int n = 0;
  char *p = line;
  while (n < maxf) {
    if (*p == '"') {
      p++;
      field[n++] = p;
      char *w = p;
      while (*p) {
        if (*p == '"' && p[1] == '"') { *w++ = '"'; p += 2; continue; }
        if (*p == '"') { p++; break; }
        *w++ = *p++;
      }
      *w = 0;
      if (*p == ',') { p++; continue; }
      break;
    } else {
      field[n++] = p;
      while (*p && *p != ',') { p++; }
      if (*p == ',') { *p++ = 0; continue; }
      break;
    }
  }
  return n;
}

static void strip_eol(char *s) {
  size_t l = strlen(s);
  while (l > 0 && (s[l - 1] == '\n' || s[l - 1] == '\r')) { s[--l] = 0; }
}

//
// ---------------------------------------------------------------
// Ablagen (ablagen.csv)
// ---------------------------------------------------------------
//
static void ablagen_write_defaults(void) {
  FILE *fp = fopen(ABL_FILE, "w");
  if (!fp) { return; }
  fprintf(fp, "Name,FreqMin,FreqMax,Offset,Duplex\n");
  fprintf(fp, "10m,29.620000,29.700000,0.100000,-\n");
  fprintf(fp, "2m,145.600000,145.800000,0.600000,-\n");
  fprintf(fp, "70cm,438.025000,439.425000,7.600000,-\n");
  fprintf(fp, "23cm,1298.000000,1300.000000,28.000000,-\n");
  fclose(fp);
}

static void ablagen_load_unlocked(void) {
  ablage_count = 0;
  FILE *fp = fopen(ABL_FILE, "r");
  if (!fp) {
    ablagen_write_defaults();
    fp = fopen(ABL_FILE, "r");
    if (!fp) { return; }
  }
  char line[512];
  int lineno = 0;
  while (fgets(line, sizeof(line), fp)) {
    lineno++;
    strip_eol(line);
    char *s = line;
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) { s += 3; }
    if (s[0] == 0 || s[0] == '#') { continue; }
    char *f[8];
    int n = csv_split(s, f, 8);
    if (lineno == 1 && !strcasecmp(f[0], "Name")) { continue; }      // header
    if (n < 4) {
      t_print("%s: %s line %d ignored (too few fields)\n", __func__, ABL_FILE, lineno);
      continue;
    }
    ABLAGE a;
    memset(&a, 0, sizeof(a));
    snprintf(a.name, sizeof(a.name), "%s", f[0]);
    a.fmin = mhz_to_hz(f[1]);
    a.fmax = mhz_to_hz(f[2]);
    long long off = mhz_to_hz(f[3]);
    const char *dup = (n > 4) ? f[4] : "-";
    a.offset = (dup[0] == '+') ? off : -off;
    if (a.fmin <= 0 || a.fmax <= a.fmin) {
      t_print("%s: %s line %d ignored (bad range)\n", __func__, ABL_FILE, lineno);
      continue;
    }
    for (int i = 0; i < ablage_count; i++) {
      if (a.fmin <= ablage[i].fmax && a.fmax >= ablage[i].fmin) {
        t_print("%s: %s line %d overlaps '%s' (first match wins)\n", __func__, ABL_FILE, lineno, ablage[i].name);
      }
    }
    if (ablage_count < ABL_MAX) { ablage[ablage_count++] = a; }
  }
  fclose(fp);
}

void chan_reload_ablagen(void) {
  chan_ensure_loaded();
  g_mutex_lock(&chan_mutex);
  ablagen_load_unlocked();
  chan_gen++;
  g_mutex_unlock(&chan_mutex);
}

//
// ---------------------------------------------------------------
// Kanalliste (kanaele.csv, CHIRP-Format)
// ---------------------------------------------------------------
//
static int col_index(char **hdr, int n, const char *name) {
  for (int i = 0; i < n; i++) {
    if (!strcasecmp(hdr[i], name)) { return i; }
  }
  return -1;
}

//
// Reads a CHIRP CSV file into dst[] (max maxn entries). Returns number of
// channels read, or -1 if the file could not be opened / has no header.
//
static int chan_read_file(const char *path, FMCHAN *dst, int maxn) {
  FILE *fp = fopen(path, "r");
  if (!fp) { return -1; }
  char line[1024];
  char *hdr[40];
  int hn = 0;
  int cName = -1, cFreq = -1, cDup = -1, cOff = -1, cTone = -1, cR = -1, cC = -1, cMode = -1, cStep = -1;
  int count = 0;
  int lineno = 0;
  while (fgets(line, sizeof(line), fp)) {
    lineno++;
    strip_eol(line);
    char *s = line;
    if ((unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) { s += 3; }
    if (s[0] == 0) { continue; }
    if (hn == 0) {
      hn = csv_split(s, hdr, 40);
      cName = col_index(hdr, hn, "Name");
      cFreq = col_index(hdr, hn, "Frequency");
      cDup  = col_index(hdr, hn, "Duplex");
      cOff  = col_index(hdr, hn, "Offset");
      cTone = col_index(hdr, hn, "Tone");
      cR    = col_index(hdr, hn, "rToneFreq");
      cC    = col_index(hdr, hn, "cToneFreq");
      cMode = col_index(hdr, hn, "Mode");
      cStep = col_index(hdr, hn, "TStep");
      if (cFreq < 0) {
        t_print("%s: %s: no 'Frequency' column\n", __func__, path);
        fclose(fp);
        return -1;
      }
      //
      // The header strings point into 'line', which is reused: copy them
      // (only the indices are needed from now on, so nothing to do).
      //
      hn = 1;
      continue;
    }
    char *f[40];
    int n = csv_split(s, f, 40);
    if (cFreq >= n) { continue; }
    long long freq = mhz_to_hz(f[cFreq]);
    if (freq <= 0) {
      t_print("%s: %s line %d ignored (no frequency)\n", __func__, path, lineno);
      continue;
    }
    if (count >= maxn) {
      t_print("%s: too many channels, rest ignored\n", __func__);
      break;
    }
    FMCHAN c;
    memset(&c, 0, sizeof(c));
    c.freq = freq;
    c.mode = CHAN_NFM;
    if (cName >= 0 && cName < n) {
      snprintf(c.name, sizeof(c.name), "%s", f[cName]);
    } else {
      snprintf(c.name, sizeof(c.name), "K%d", count + 1);
    }
    c.duplex = CHAN_DUP_SIMPLEX;
    long long off = (cOff >= 0 && cOff < n) ? mhz_to_hz(f[cOff]) : 0;
    if (cDup >= 0 && cDup < n) {
      const char *d = f[cDup];
      if (d[0] == '+') { c.duplex = CHAN_DUP_PLUS; }
      else if (d[0] == '-') { c.duplex = CHAN_DUP_MINUS; }
      else if (!strcasecmp(d, "split")) { c.duplex = CHAN_DUP_SPLIT; }
    }
    c.offset = off;
    if (c.duplex != CHAN_DUP_SPLIT && off == 0) { c.duplex = CHAN_DUP_SIMPLEX; }
    c.rtone = (cR >= 0 && cR < n) ? atof(f[cR]) : 88.5;
    c.ctone = (cC >= 0 && cC < n) ? atof(f[cC]) : 88.5;
    c.tone_mode = CHAN_TONE_NONE;
    if (cTone >= 0 && cTone < n) {
      if (!strcasecmp(f[cTone], "Tone")) { c.tone_mode = CHAN_TONE_TONE; }
      else if (!strcasecmp(f[cTone], "TSQL")) { c.tone_mode = CHAN_TONE_TSQL; }
    }
    if (cMode >= 0 && cMode < n) { c.mode = chan_mode_from_string(f[cMode]); }
    c.step = (cStep >= 0 && cStep < n) ? (int) llround(atof(f[cStep]) * 1000.0) : 0;
    dst[count++] = c;
  }
  fclose(fp);
  return (hn == 0) ? -1 : count;
}

static int chan_write_file(const char *path) {
  FILE *fp = fopen(path, "w");
  if (!fp) { return -1; }
  fprintf(fp, "Location,Name,Frequency,Duplex,Offset,Tone,rToneFreq,cToneFreq,DtcsCode,DtcsPolarity,"
          "RxDtcsCode,CrossMode,Mode,TStep,Skip,Power,Comment,URCALL,RPT1CALL,RPT2CALL,DVCODE\n");
  for (int i = 0; i < fmchan_count; i++) {
    const FMCHAN *c = &fmchan[i];
    char name[CHAN_NAME_LEN];
    snprintf(name, sizeof(name), "%s", c->name);
    for (char *p = name; *p; p++) { if (*p == ',' || *p == '"') { *p = ' '; } }
    const char *dup = "";
    switch (c->duplex) {
    case CHAN_DUP_PLUS:  dup = "+"; break;
    case CHAN_DUP_MINUS: dup = "-"; break;
    case CHAN_DUP_SPLIT: dup = "split"; break;
    default: break;
    }
    const char *tone = (c->tone_mode == CHAN_TONE_TONE) ? "Tone" : (c->tone_mode == CHAN_TONE_TSQL) ? "TSQL" : "";
    fprintf(fp, "%d,%s,%.6f,%s,%.6f,%s,%.1f,%.1f,023,NN,023,Tone->Tone,%s,%.2f,,5.0W,,,,,\n",
            i + 1, name, (double) c->freq * 1E-6, dup, (double) c->offset * 1E-6, tone,
            c->rtone, c->ctone, chan_mode_string(c->mode), (c->step > 0) ? (double) c->step * 1E-3 : 12.5);
  }
  fclose(fp);
  return 0;
}

void chan_ensure_loaded(void) {
  if (chan_loaded) { return; }
  g_mutex_lock(&chan_mutex);
  if (!chan_loaded) {
    int n = chan_read_file(CHAN_FILE, fmchan, CHAN_MAX);
    fmchan_count = (n > 0) ? n : 0;
    ablagen_load_unlocked();
    chan_gen++;
    chan_loaded = 1;
  }
  g_mutex_unlock(&chan_mutex);
}

int chan_save(void) {
  chan_ensure_loaded();
  g_mutex_lock(&chan_mutex);
  int rc = chan_write_file(CHAN_FILE);
  chan_gen++;
  g_mutex_unlock(&chan_mutex);
  return rc;
}

int chan_import(const char *path, int append) {
  chan_ensure_loaded();
  static FMCHAN tmp[CHAN_MAX];
  int n = chan_read_file(path, tmp, CHAN_MAX);
  if (n < 0) { return -1; }
  g_mutex_lock(&chan_mutex);
  if (!append) { fmchan_count = 0; }
  int added = 0;
  for (int i = 0; i < n && fmchan_count < CHAN_MAX; i++) {
    fmchan[fmchan_count++] = tmp[i];
    added++;
  }
  chan_write_file(CHAN_FILE);
  chan_gen++;
  g_mutex_unlock(&chan_mutex);
  return added;
}

int chan_export(const char *path) {
  chan_ensure_loaded();
  g_mutex_lock(&chan_mutex);
  int rc = chan_write_file(path);
  g_mutex_unlock(&chan_mutex);
  return rc;
}

int chan_add_current(void) {
  chan_ensure_loaded();
  if (fmchan_count >= CHAN_MAX) { return -1; }
  FMCHAN c;
  memset(&c, 0, sizeof(c));
  int id = active_receiver->id;
  c.freq = vfo[id].ctun ? vfo[id].ctun_frequency : vfo[id].frequency;
  int m = vfo[id].mode;
  c.mode = (m == modeAM) ? CHAN_AM : (m == modeFMN && vfo[id].deviation >= 4000) ? CHAN_FM : CHAN_NFM;
  c.duplex = CHAN_DUP_SIMPLEX;
  if (split) {
    int tid = 1 - id;
    long long tf = vfo[tid].ctun ? vfo[tid].ctun_frequency : vfo[tid].frequency;
    long long d = tf - c.freq;
    if (d > 0) { c.duplex = CHAN_DUP_PLUS; c.offset = d; }
    else if (d < 0) { c.duplex = CHAN_DUP_MINUS; c.offset = -d; }
  }
  c.rtone = c.ctone = 88.5;
  if (transmitter != NULL && transmitter->ctcss_enabled) {
    c.tone_mode = CHAN_TONE_TONE;
    c.rtone = c.ctone = ctcss_frequencies[transmitter->ctcss];
  }
  c.step = vfo[id].step;
  g_mutex_lock(&chan_mutex);
  snprintf(c.name, sizeof(c.name), "K%d", fmchan_count + 1);
  fmchan[fmchan_count] = c;
  int idx = fmchan_count++;
  chan_write_file(CHAN_FILE);
  chan_gen++;
  g_mutex_unlock(&chan_mutex);
  return idx;
}

void chan_delete(int index) {
  chan_ensure_loaded();
  g_mutex_lock(&chan_mutex);
  if (index >= 0 && index < fmchan_count) {
    for (int i = index; i < fmchan_count - 1; i++) { fmchan[i] = fmchan[i + 1]; }
    fmchan_count--;
    chan_write_file(CHAN_FILE);
    chan_gen++;
  }
  g_mutex_unlock(&chan_mutex);
}

//
// ---------------------------------------------------------------
// Auto-Ablage
// ---------------------------------------------------------------
//
long long chan_tx_offset(void) {
  if (!auto_ablage || split || radio_is_remote) { return 0; }
  int id = active_receiver->id;
  if (vfo[id].mode != modeFMN) { return 0; }
  chan_ensure_loaded();
  long long f = vfo[id].ctun ? vfo[id].ctun_frequency : vfo[id].frequency;
  g_mutex_lock(&chan_mutex);
  if (cache_gen == chan_gen && cache_f == f) {
    long long r = cache_off;
    g_mutex_unlock(&chan_mutex);
    return r;
  }
  long long result = 0;
  int found = 0;
  //
  // 1. channel list: closest channel within tolerance. This wins, even
  //    if it is a simplex channel (offset 0).
  //
  long long bestd = 1LL << 60;
  for (int i = 0; i < fmchan_count; i++) {
    const FMCHAN *c = &fmchan[i];
    long long tol = 2500;
    if (c->step > 0 && c->step / 2 < tol) { tol = c->step / 2; }
    long long d = llabs(c->freq - f);
    if (d <= tol && d < bestd) {
      bestd = d;
      result = chan_signed_offset(c);
      found = 1;
    }
  }
  //
  // 2. range table
  //
  if (!found) {
    for (int i = 0; i < ablage_count; i++) {
      if (f >= ablage[i].fmin && f <= ablage[i].fmax) {
        result = ablage[i].offset;
        break;
      }
    }
  }
  cache_gen = chan_gen;
  cache_f = f;
  cache_off = result;
  g_mutex_unlock(&chan_mutex);
  return result;
}

//
// ---------------------------------------------------------------
// Recall
// ---------------------------------------------------------------
//
static void chan_apply_vfo(int id, long long f, int chanmode) {
  int mode = (chanmode == CHAN_AM) ? modeAM : modeFMN;
  int dev  = (chanmode == CHAN_FM) ? 5000 : 2500;
  int b = get_band_from_frequency(f);
  const BAND *band = band_get_band(b);
  const BANDSTACK *bandstack = bandstack_get_bandstack(b);
  int oldmode = vfo[id].mode;
  vfo[id].mode = mode;
  if (oldmode != mode) {
    vfo[id].filter = filterF5;
    if (id < receivers) { profiles_load_rxtx_profile(receiver[id]); }
  }
  vfo[id].band           = b;
  vfo[id].bandstack      = bandstack->current_entry;
  vfo[id].frequency      = f;
  vfo[id].ctun_frequency = f;
  vfo[id].ctun           = 0;
  vfo[id].lo             = band->frequencyLO + band->errorLO;
  if (mode == modeFMN) { vfo[id].deviation = dev; }
}

void chan_recall(int index) {
  chan_ensure_loaded();
  if (radio_is_remote) { return; }
  if (radio_is_transmitting()) { return; }
  FMCHAN c;
  g_mutex_lock(&chan_mutex);
  if (index < 0 || index >= fmchan_count) {
    g_mutex_unlock(&chan_mutex);
    return;
  }
  c = fmchan[index];
  chan_cur = index;
  chan_last_freq = (int) c.freq;
  g_mutex_unlock(&chan_mutex);
  int id = active_receiver->id;
  chan_apply_vfo(id, c.freq, c.mode);
  long long off = chan_signed_offset(&c);
  if (off != 0) {
    chan_apply_vfo(1 - id, c.freq + off, c.mode);
  }
  if (c.step > 0) {
    for (int i = 0; i < STEPS; i++) {
      if (vfo_get_step_from_index(i) == c.step) {
        vfo_id_set_step_from_index(id, i);
        break;
      }
    }
  }
  radio_set_split(off != 0);
  if (transmitter != NULL) {
    if (c.tone_mode != CHAN_TONE_NONE) {
      double hz = (c.tone_mode == CHAN_TONE_TSQL) ? c.ctone : c.rtone;
      transmitter->ctcss = chan_ctcss_index(hz);
      transmitter->ctcss_enabled = 1;
    } else {
      transmitter->ctcss_enabled = 0;
    }
    tx_set_ctcss(transmitter);
  }
  vfo_vfos_changed();
}

//
// ---------------------------------------------------------------
// Channel mode
// ---------------------------------------------------------------
//
// A channel is usable if the radio can receive it and it does not lie in
// a transverter band (no automatic jumps into XVTR channels).
//
static int chan_is_valid(const FMCHAN *c) {
  long long f = c->freq;
  if (radio == NULL) { return 0; }
  if (f < radio->frequency_min || f > radio->frequency_max) { return 0; }
  int b = get_band_from_frequency(f);
  if (b < 0 || b >= BANDS) { return 0; }
  return 1;
}

// index of the channel the active VFO is on, -1 if none (chan_mutex held)
static int chan_find_current(void) {
  int id = active_receiver->id;
  long long f = vfo[id].ctun ? vfo[id].ctun_frequency : vfo[id].frequency;
  if (chan_cur >= 0 && chan_cur < fmchan_count && fmchan[chan_cur].freq == f) { return chan_cur; }
  for (int i = 0; i < fmchan_count; i++) {
    if (fmchan[i].freq == f) { return i; }
  }
  return -1;
}

int chan_display_name(char *buf, size_t len) {
  if (!chan_mode || radio_is_remote) { return 0; }
  int found = 0;
  g_mutex_lock(&chan_mutex);
  int i = chan_find_current();
  if (i >= 0) {
    snprintf(buf, len, "%s", fmchan[i].name);
    found = 1;
  }
  g_mutex_unlock(&chan_mutex);
  return found && buf[0] != 0;
}

static void chan_jump(int n) {
  if (n == 0 || radio_is_remote || radio_is_transmitting()) { return; }
  chan_ensure_loaded();
  int dir = (n > 0) ? 1 : -1;
  int steps = abs(n);
  int target = -1;
  g_mutex_lock(&chan_mutex);
  int cnt = fmchan_count;
  if (cnt > 0) {
    int idx = chan_find_current();
    // no channel active: start in front of the first / behind the last one
    if (idx < 0) { idx = (dir > 0) ? cnt - 1 : 0; }
    for (int s = 0; s < steps; s++) {
      int tries = 0;
      int next = idx;
      do {
        next = ((next + dir) % cnt + cnt) % cnt;     // wraps around
        tries++;
      } while (!chan_is_valid(&fmchan[next]) && tries <= cnt);
      if (!chan_is_valid(&fmchan[next])) { idx = -1; break; }   // nothing usable
      idx = next;
    }
    target = idx;
  }
  g_mutex_unlock(&chan_mutex);
  if (target >= 0) { chan_recall(target); }
}

static gboolean chan_jump_idle(gpointer data) {
  chan_jump(GPOINTER_TO_INT(data));
  return FALSE;
}

void chan_jump_async(int steps) {
  g_idle_add(chan_jump_idle, GINT_TO_POINTER(steps));
}

static gboolean chan_mode_idle(gpointer data) {
  //
  // Entering channel mode: go to the last used channel if it is still
  // usable, else to the first usable one. (Already on a channel: stay.)
  //
  chan_ensure_loaded();
  int target = -1;
  g_mutex_lock(&chan_mutex);
  if (fmchan_count > 0 && chan_find_current() < 0) {
    for (int i = 0; i < fmchan_count; i++) {
      if (fmchan[i].freq == chan_last_freq && chan_is_valid(&fmchan[i])) { target = i; break; }
    }
    for (int i = 0; target < 0 && i < fmchan_count; i++) {
      if (chan_is_valid(&fmchan[i])) { target = i; }
    }
  }
  g_mutex_unlock(&chan_mutex);
  if (target >= 0) { chan_recall(target); }
  g_idle_add(ext_vfo_update, NULL);
  return FALSE;
}

void chan_mode_set(int on) {
  chan_mode = on ? 1 : 0;
  if (chan_mode) { g_idle_add(chan_mode_idle, NULL); }
  else { g_idle_add(ext_vfo_update, NULL); }
}
