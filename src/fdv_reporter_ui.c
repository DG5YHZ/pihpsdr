// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/* FreeDV Reporter for piHPSDR: station window, and the timer that tells the
 * reporter client (reporter.c) what the radio is doing.  Behaves like FreeDV:
 * visible only while RADE is in use, reports frequency, TX state, status
 * message and the callsigns heard; QSY requests in both directions.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <gtk/gtk.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "message.h"
#include "mode.h"
#include "radio.h"
#include "rade_rx.h"
#include "rade_tx.h"
#include "receiver.h"
#include "fdv_reporter.h"
#include "fdv_reporter_ui.h"
#include "transmitter.h"
#include "vfo.h"

int  reporter_enabled = 0;
char reporter_call[16] = "";
char reporter_grid[12] = "";
char reporter_msg[128] = "";
char reporter_host[128] = "";
int  reporter_accept_qsy = 0;
int  reporter_f_band = 0;
int  reporter_f_recent = 0;
int  reporter_f_dist = 0;
int  reporter_f_mode = 0;

#define RECENT_SECONDS (15 * 60)

// filter choices; index 0 = off
static const struct { const char *name; double lo, hi; } bands[] = {   // MHz
  {"All bands", 0, 0}, {"160m", 1.8, 2.0}, {"80m", 3.5, 4.0}, {"60m", 5.25, 5.45}, {"40m", 7.0, 7.3},
  {"30m", 10.1, 10.15}, {"20m", 14.0, 14.35}, {"17m", 18.068, 18.168}, {"15m", 21.0, 21.45},
  {"12m", 24.89, 24.99}, {"10m", 28.0, 29.7}, {"6m", 50.0, 54.0}, {"4m", 70.0, 70.5},
  {"2m", 144.0, 148.0}, {"70cm", 420.0, 450.0}, {"Other", 0, 0}
};
#define NBANDS ((int)(sizeof(bands) / sizeof(bands[0])))
static const int distances[] = {0, 300, 500, 1000, 2000, 3000, 5000, 10000};
#define NDIST ((int)(sizeof(distances) / sizeof(distances[0])))
static const char *modes[] = {"All modes", "RADEV1", "RADEV2"};

enum {
  C_SID, C_CALL, C_GRID, C_KM, C_HDG, C_VERSION, C_FREQ, C_MODE, C_STATE, C_MSG,
  C_LASTTX, C_RXCALL, C_RXMODE, C_SNR, C_UPDATE, C_HZ, C_SIDEBAND, C_BG, C_SHOW, NCOL
};

static GtkWidget    *win = NULL;
static GtkWidget    *chk, *e_call, *e_grid, *e_msg, *lbl_status, *lbl_note, *lbl_count, *view;
static int           filter_dirty;
static GtkListStore *store = NULL;
static GHashTable   *rows = NULL;       // sid -> GtkTreeIter
static unsigned      shown_generation;
static char          shown_grid[12];
static char          note[200];
static guint         timer_id = 0;

static reporter_station_t snap[REPORTER_MAX_STATIONS];

// ---- radio -> reporter ----

// receiver with RADE selected, NULL if none
static RECEIVER *rade_receiver(void) {
  for (int i = 0; i < receivers; i++) {
    if (receiver[i] != NULL && receiver[i]->rade_mode != 0) { return receiver[i]; }
  }

  return NULL;
}

static long long dial_freq(int id) {
  return vfo[id].ctun ? vfo[id].ctun_frequency : vfo[id].frequency;
}

static int plausible_call(const char *c) {
  int len = strlen(c), digit = 0, letter = 0;

  for (int i = 0; i < len; i++) {
    if (g_ascii_isdigit(c[i])) { digit = 1; }
    else if (g_ascii_isalpha(c[i])) { letter = 1; }
    else if (c[i] != '/') { return 0; }
  }

  return len >= 3 && digit && letter;
}

static int valid_grid(const char *g) {
  int len = strlen(g);

  if (len != 4 && len != 6) { return 0; }

  if (g_ascii_toupper(g[0]) < 'A' || g_ascii_toupper(g[0]) > 'R') { return 0; }

  if (g_ascii_toupper(g[1]) < 'A' || g_ascii_toupper(g[1]) > 'R') { return 0; }

  if (!g_ascii_isdigit(g[2]) || !g_ascii_isdigit(g[3])) { return 0; }

  if (len == 6) {
    for (int i = 4; i < 6; i++) {
      if (g_ascii_toupper(g[i]) < 'A' || g_ascii_toupper(g[i]) > 'X') { return 0; }
    }
  }

  return 1;
}

static void apply_config(void) {
  if (!reporter_enabled) {
    reporter_configure(NULL);
    return;
  }

  reporter_config_t cfg;
  memset(&cfg, 0, sizeof(cfg));
  snprintf(cfg.host, sizeof(cfg.host), "%s", reporter_host);

  // without a valid callsign and locator: view only
  if (plausible_call(reporter_call) && valid_grid(reporter_grid)) {
    snprintf(cfg.call, sizeof(cfg.call), "%s", reporter_call);
    snprintf(cfg.grid, sizeof(cfg.grid), "%s", reporter_grid);
  }

  snprintf(cfg.version, sizeof(cfg.version), "piHPSDR RADE");
  cfg.rx_only = (transmitter == NULL);
  reporter_configure(&cfg);
  reporter_set_message(reporter_msg);
}

static void radio_to_reporter(void) {
  static long long     pending_freq = 0;
  static int           stable = 0, synced_ticks = 0;
  static unsigned long calls = 0;
  static char          synced_call[33] = "";
  rade_rx_status_t st;
  rade_rx_get_status(&st);
  RECEIVER *rx = rade_receiver();
  int visible = 0, transmitting = tx_rade_is_on();
  long long freq = 0;
  int mode = modeUSB;
  char mode_name[16] = "RADEV1";

  if (rx != NULL) {
    mode = vfo[rx->id].mode;
    visible = st.active && (mode == modeDIGU || mode == modeDIGL);
    freq = transmitting ? vfo_get_tx_freq() : dial_freq(rx->id);
    snprintf(mode_name, sizeof(mode_name), "RADEV%d", rx->rade_mode);
  }

  if (visible) {
    // do not report every step while tuning
    if (freq != pending_freq) { pending_freq = freq; stable = 0; }
    else if (stable < 100) { stable++; }

    if ((stable >= 3 || transmitting) && freq > 0) {
      reporter_set_freq((uint64_t)freq, mode == modeDIGL ? "LSB" : "USB");
    }
  }

  reporter_set_tx(mode_name, visible && transmitting);
  reporter_set_hidden(!visible);

  if (st.call_count != calls) {
    calls = st.call_count;

    if (visible && stable >= 3 && plausible_call(st.callsign)) {
      snprintf(synced_call, sizeof(synced_call), "%s", st.callsign);
      reporter_send_rx(synced_call, mode_name, (int)lrintf(st.call_snr));
      synced_ticks = 0;
    }
  } else if (visible && st.sync && !radio_is_transmitting() && stable >= 3) {
    // "receiving something", once per second, as FreeDV does for RADE
    if (++synced_ticks >= 2) {
      synced_ticks = 0;
      reporter_send_rx(synced_call, mode_name, (int)lrintf(st.snr_db));
    }
  }

  if (!st.sync && !radio_is_transmitting()) { synced_call[0] = 0; }
}

// ---- station list ----

static int grid_position(const char *g, double *lat, double *lon) {
  if (!valid_grid(g)) { return 0; }

  *lon = (g_ascii_toupper(g[0]) - 'A') * 20.0 - 180.0 + (g[2] - '0') * 2.0;
  *lat = (g_ascii_toupper(g[1]) - 'A') * 10.0 - 90.0 + (g[3] - '0');

  if (g[4] != 0) {
    *lon += (g_ascii_toupper(g[4]) - 'A') / 12.0 + 1.0 / 24.0;
    *lat += (g_ascii_toupper(g[5]) - 'A') / 24.0 + 1.0 / 48.0;
  } else {
    *lon += 1.0;
    *lat += 0.5;
  }

  return 1;
}

static void distance(const char *a, const char *b, int *km, int *hdg) {
  double la1, lo1, la2, lo2;
  const double r = G_PI / 180.0;
  *km = -1;
  *hdg = -1;

  if (!grid_position(a, &la1, &lo1) || !grid_position(b, &la2, &lo2)) { return; }

  double dlat = (la2 - la1) * r, dlon = (lo2 - lo1) * r;
  double h = sin(dlat / 2) * sin(dlat / 2) + cos(la1 * r) * cos(la2 * r) * sin(dlon / 2) * sin(dlon / 2);
  *km = (int)lrint(2.0 * 6371.0 * asin(sqrt(h > 1.0 ? 1.0 : h)));
  double b0 = atan2(sin(dlon) * cos(la2 * r),
                    cos(la1 * r) * sin(la2 * r) - sin(la1 * r) * cos(la2 * r) * cos(dlon)) / r;
  *hdg = ((int)lrint(b0) + 360) % 360;
}

// "2026-12-11T10:11:12.5+00:00" -> "10:11:12" (UTC as sent by the server)
static const char *clock_of(const char *iso, char *out, int len) {
  const char *t = strchr(iso, 'T');
  snprintf(out, len, "%.8s", t != NULL ? t + 1 : iso);
  return out;
}

static int band_of(double mhz) {
  for (int i = 1; i < NBANDS - 1; i++) {
    if (mhz >= bands[i].lo && mhz <= bands[i].hi) { return i; }
  }

  return NBANDS - 1;
}

// last report of the station within 15 min?  "2026-12-11T10:11:12.123456+00:00";
// the end of the offset may be cut off (field length), so read it by hand
static int is_recent(const char *iso, gint64 now) {
  int y, mo, d, h, mi, sec, oh = 0, om = 0;

  if (sscanf(iso, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &sec) != 6) { return 0; }

  GDateTime *t = g_date_time_new_utc(y, mo, d, h, mi, sec);

  if (t == NULL) { return 0; }

  gint64 when = g_date_time_to_unix(t);
  g_date_time_unref(t);
  const char *z = strpbrk(iso + 19, "+-");

  if (z != NULL && sscanf(z + 1, "%2d:%2d", &oh, &om) >= 1) {
    when -= (*z == '+' ? 1 : -1) * (oh * 3600 + om * 60);
  }

  return now - when <= RECENT_SECONDS;
}

// all active filters must match
static int station_shown(const reporter_station_t *s, int km, gint64 now) {
  if (reporter_f_band > 0 && (s->freq == 0 || band_of(s->freq * 1e-6) != reporter_f_band)) { return 0; }

  if (reporter_f_recent && !is_recent(s->last_update, now)) { return 0; }

  if (reporter_f_dist > 0 && (km < 0 || km > distances[reporter_f_dist])) { return 0; }

  if (reporter_f_mode > 0 && strcmp(s->mode, modes[reporter_f_mode]) != 0) { return 0; }

  return 1;
}

static void refresh_list(void) {
  static gint64 last = 0;
  unsigned g = reporter_generation();
  gint64 now = g_get_real_time() / G_USEC_PER_SEC;
  // the age filter changes with time alone
  int aged = reporter_f_recent && now - last >= 10;

  if (g == shown_generation && strcmp(shown_grid, reporter_grid) == 0 && !filter_dirty && !aged) { return; }

  filter_dirty = 0;
  last = now;
  int shown = 0;

  shown_generation = g;
  snprintf(shown_grid, sizeof(shown_grid), "%s", reporter_grid);
  int n = reporter_snapshot(snap, REPORTER_MAX_STATIONS);
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);

  for (int i = 0; i < n; i++) {
    reporter_station_t *s = &snap[i];
    GtkTreeIter *it = g_hash_table_lookup(rows, s->sid);

    if (it == NULL) {
      GtkTreeIter tmp;
      gtk_list_store_append(store, &tmp);
      it = gtk_tree_iter_copy(&tmp);
      g_hash_table_insert(rows, g_strdup(s->sid), it);
    }

    g_hash_table_add(seen, s->sid);
    int km, hdg;
    distance(reporter_grid, s->grid, &km, &hdg);
    int show = station_shown(s, km, now);
    shown += show;
    char t1[16], t2[16];
    gtk_list_store_set(store, it,
                       C_SID, s->sid, C_CALL, s->call, C_GRID, s->grid, C_KM, km, C_HDG, hdg,
                       C_VERSION, s->version, C_FREQ, s->freq * 1e-6, C_MODE, s->mode,
                       C_STATE, s->rx_only ? "RX only" : (s->transmitting ? "TX" : "RX"),
                       C_MSG, s->msg, C_LASTTX, clock_of(s->last_tx, t1, sizeof(t1)),
                       C_RXCALL, s->has_rx ? (s->rx_call[0] ? s->rx_call : "--") : "",
                       C_RXMODE, s->rx_mode, C_SNR, s->has_rx ? s->rx_snr : -999,
                       C_UPDATE, clock_of(s->last_update, t2, sizeof(t2)),
                       C_HZ, (gint64)s->freq, C_SIDEBAND, s->sideband,
                       C_BG, s->transmitting ? "#ff9999" : NULL, C_SHOW, show, -1);
  }

  GHashTableIter hi;
  gpointer key, value;
  g_hash_table_iter_init(&hi, rows);

  while (g_hash_table_iter_next(&hi, &key, &value)) {
    if (!g_hash_table_contains(seen, key)) {
      gtk_list_store_remove(store, (GtkTreeIter *)value);
      g_hash_table_iter_remove(&hi);
    }
  }

  g_hash_table_destroy(seen);
  char text[64];
  snprintf(text, sizeof(text), "%d of %d stations", shown, n);
  gtk_label_set_text(GTK_LABEL(lbl_count), text);
}

static void tune_to(long long hz, const char *sideband);

static void follow_qsy(const reporter_qsy_t *q) {
  RECEIVER *rx = rade_receiver();
  const char *why = NULL;

  if (!reporter_accept_qsy) { why = "not accepted"; }
  else if (rx == NULL || (vfo[rx->id].mode != modeDIGU && vfo[rx->id].mode != modeDIGL)) { why = "RADE not active"; }
  else if (radio_is_transmitting()) { why = "ignored while transmitting"; }
  else if (q->freq < 100000 || q->freq > 500000000) { why = "invalid frequency"; }
  else { tune_to((long long)q->freq, q->sideband); }

  size_t len = strlen(note);
  snprintf(note + len, sizeof(note) - len, "  -  %s", why != NULL ? why : "accepted");
  t_print("reporter: QSY %s\n", why != NULL ? why : "accepted");
}

static gboolean timer_cb(gpointer data) {
  static int tick = 0;
  static unsigned qsy_count = 0;
  radio_to_reporter();
  reporter_qsy_t q;
  reporter_last_qsy(&q);

  if (q.count != qsy_count) {
    qsy_count = q.count;
    snprintf(note, sizeof(note), "QSY request from %s: %.4f MHz %s %s", q.call, q.freq * 1e-6, q.sideband, q.message);
    t_print("reporter: %s\n", note);
    follow_qsy(&q);
  }

  if (win != NULL && (++tick & 1)) {
    char s[160], text[256];
    reporter_status(s, sizeof(s));
    RECEIVER *rx = rade_receiver();
    int mode = rx != NULL ? vfo[rx->id].mode : modeUSB;
    snprintf(text, sizeof(text), "%s%s%s", s,
             reporter_is_reporting() && (rx == NULL || (mode != modeDIGU && mode != modeDIGL))
             ? "  -  hidden (needs RADE on and DIGU or DIGL)" : "",
             "");
    gtk_label_set_text(GTK_LABEL(lbl_status), text);
    gtk_label_set_text(GTK_LABEL(lbl_note), note);
    refresh_list();
  }

  return TRUE;
}

// ---- window ----

static void tune_to(long long hz, const char *sideband) {
  if (hz <= 0) { return; }

  if (radio_is_transmitting()) {
    snprintf(note, sizeof(note), "No frequency change while transmitting");
    return;
  }

  RECEIVER *rx = rade_receiver();
  int id = rx != NULL ? rx->id : active_receiver->id;
  int want = hz < 10000000LL ? modeDIGL : modeDIGU;

  if (strcmp(sideband, "USB") == 0) { want = modeDIGU; }

  if (strcmp(sideband, "LSB") == 0) { want = modeDIGL; }

  vfo_id_set_frequency(id, hz);

  if (vfo[id].mode != want) { vfo_id_mode_changed(id, want); }
}

static int selected(GtkTreeIter *it) {
  GtkTreeModel *model;
  return gtk_tree_selection_get_selected(gtk_tree_view_get_selection(GTK_TREE_VIEW(view)), &model, it);
}

// the model the view shows: filtered and sorted
static GtkTreeModel *shown_model(void) {
  return gtk_tree_view_get_model(GTK_TREE_VIEW(view));
}

static void tune_cb(GtkWidget *w, gpointer data) {
  GtkTreeIter it;

  if (!selected(&it)) { return; }

  gint64 hz;
  gchar *sb;
  gtk_tree_model_get(shown_model(), &it, C_HZ, &hz, C_SIDEBAND, &sb, -1);
  tune_to(hz, sb != NULL ? sb : "");
  g_free(sb);
}

static void row_activated_cb(GtkTreeView *tv, GtkTreePath *path, GtkTreeViewColumn *col, gpointer data) {
  tune_cb(NULL, NULL);
}

static void qsy_cb(GtkWidget *w, gpointer data) {
  GtkTreeIter it;
  RECEIVER *rx = rade_receiver();

  if (!selected(&it) || rx == NULL || !reporter_is_reporting()) {
    snprintf(note, sizeof(note), "QSY request: select a station; needs RADE and a reporting connection");
    return;
  }

  gchar *sid, *call;
  gtk_tree_model_get(shown_model(), &it, C_SID, &sid, C_CALL, &call, -1);
  long long hz = dial_freq(rx->id);
  reporter_send_qsy(sid, hz, vfo[rx->id].mode == modeDIGL ? "LSB" : "USB", "");
  snprintf(note, sizeof(note), "QSY request sent to %s: %.4f MHz", call, hz * 1e-6);
  g_free(sid);
  g_free(call);
}

static void accept_cb(GtkWidget *w, gpointer data) {
  reporter_accept_qsy = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w));
  radio_save_state();
}

static void filter_cb(GtkWidget *w, gpointer data) {
  int *value = (int *)data;
  *value = GTK_IS_COMBO_BOX(w) ? gtk_combo_box_get_active(GTK_COMBO_BOX(w))
           : gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w));
  filter_dirty = 1;
  refresh_list();
}

static void apply_cb(GtkWidget *w, gpointer data) {
  reporter_enabled = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(chk));
  gchar *call = g_ascii_strup(gtk_entry_get_text(GTK_ENTRY(e_call)), -1);
  gchar *grid = g_strdup(gtk_entry_get_text(GTK_ENTRY(e_grid)));
  g_strstrip(call);
  g_strstrip(grid);
  snprintf(reporter_call, sizeof(reporter_call), "%s", call);
  snprintf(reporter_grid, sizeof(reporter_grid), "%s", grid);
  snprintf(reporter_msg, sizeof(reporter_msg), "%s", gtk_entry_get_text(GTK_ENTRY(e_msg)));
  g_free(call);
  g_free(grid);
  gtk_entry_set_text(GTK_ENTRY(e_call), reporter_call);

  if (reporter_enabled && (!plausible_call(reporter_call) || !valid_grid(reporter_grid))) {
    snprintf(note, sizeof(note), "Callsign or locator (e.g. JN47 or JN47ab) missing or invalid: view only");
  } else {
    note[0] = 0;
  }

  apply_config();
  radio_save_state();
}

static void win_destroy_cb(GtkWidget *w, gpointer data) {
  radio_save_state();          // keep the filter settings
  win = NULL;
  store = NULL;
  g_hash_table_destroy(rows);
  rows = NULL;
}

static void num_func(GtkTreeViewColumn *col, GtkCellRenderer *r, GtkTreeModel *m, GtkTreeIter *it, gpointer data) {
  int c = GPOINTER_TO_INT(data);
  char text[24] = "";

  if (c == C_FREQ) {
    double mhz;
    gtk_tree_model_get(m, it, c, &mhz, -1);

    if (mhz > 0) { snprintf(text, sizeof(text), "%.4f", mhz); }
  } else {
    int v;
    gtk_tree_model_get(m, it, c, &v, -1);

    if (c == C_SNR ? v > -999 : v >= 0) { snprintf(text, sizeof(text), c == C_HDG ? "%d\302\260" : "%d", v); }
  }

  g_object_set(r, "text", text, NULL);
}

// by frequency, stations without one at the end
static gint freq_sort(GtkTreeModel *m, GtkTreeIter *a, GtkTreeIter *b, gpointer data) {
  double fa, fb;
  gtk_tree_model_get(m, a, C_FREQ, &fa, -1);
  gtk_tree_model_get(m, b, C_FREQ, &fb, -1);

  if (fa <= 0) { fa = 1e12; }

  if (fb <= 0) { fb = 1e12; }

  return (fa > fb) - (fa < fb);
}

static void add_column(const char *title, int c, int numeric, int width) {
  GtkCellRenderer *r = gtk_cell_renderer_text_new();
  GtkTreeViewColumn *col;

  if (numeric) {
    col = gtk_tree_view_column_new_with_attributes(title, r, "cell-background", C_BG, NULL);
    gtk_tree_view_column_set_cell_data_func(col, r, num_func, GINT_TO_POINTER(c), NULL);
    g_object_set(r, "xalign", 1.0, NULL);
  } else {
    col = gtk_tree_view_column_new_with_attributes(title, r, "text", c, "cell-background", C_BG, NULL);
  }

  if (width > 0) {
    g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    gtk_tree_view_column_set_sizing(col, GTK_TREE_VIEW_COLUMN_FIXED);
    gtk_tree_view_column_set_fixed_width(col, width);
  }

  gtk_tree_view_column_set_resizable(col, TRUE);
  gtk_tree_view_column_set_sort_column_id(col, c);
  gtk_tree_view_append_column(GTK_TREE_VIEW(view), col);
}

static GtkWidget *entry(const char *text, int max, int width) {
  GtkWidget *e = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(e), max);
  gtk_entry_set_width_chars(GTK_ENTRY(e), width);
  gtk_entry_set_text(GTK_ENTRY(e), text);
  g_signal_connect(e, "activate", G_CALLBACK(apply_cb), NULL);
  return e;
}

static GtkWidget *button(const char *text, GCallback cb) {
  GtkWidget *b = gtk_button_new_with_label(text);
  g_signal_connect(b, "clicked", cb, NULL);
  return b;
}

static GtkWidget *row_box(GtkWidget *outer) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_box_pack_start(GTK_BOX(outer), box, FALSE, FALSE, 0);
  return box;
}

static void pack(GtkWidget *box, GtkWidget *w, gboolean expand) {
  gtk_box_pack_start(GTK_BOX(box), w, expand, expand, 0);
}

static void filter_combo(GtkWidget *box, GtkWidget *combo, int *value, int n) {
  if (*value < 0 || *value >= n) { *value = 0; }

  gtk_combo_box_set_active(GTK_COMBO_BOX(combo), *value);
  g_signal_connect(combo, "changed", G_CALLBACK(filter_cb), value);
  pack(box, combo, FALSE);
}

void reporter_ui_open(GtkWidget *parent) {
  if (win != NULL) {
    gtk_window_present(GTK_WINDOW(win));
    return;
  }

  win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(parent));
  int w = 1000, h = 520;
  GdkMonitor *mon = gdk_display_get_monitor(gdk_display_get_default(), 0);

  if (mon != NULL) {
    GdkRectangle geo;
    gdk_monitor_get_geometry(mon, &geo);

    if (w > geo.width) { w = geo.width; }

    if (h > geo.height - 60) { h = geo.height - 60; }
  }

  gtk_window_set_default_size(GTK_WINDOW(win), w, h);
  GtkWidget *headerbar = gtk_header_bar_new();
  gtk_window_set_titlebar(GTK_WINDOW(win), headerbar);
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(headerbar), TRUE);
  gtk_header_bar_set_title(GTK_HEADER_BAR(headerbar), "piHPSDR - FreeDV Reporter");
  g_signal_connect(win, "destroy", G_CALLBACK(win_destroy_cb), NULL);
  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(outer), 4);
  gtk_container_add(GTK_CONTAINER(win), outer);

  GtkWidget *box = row_box(outer);
  chk = gtk_check_button_new_with_label("Enable");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(chk), reporter_enabled);
  pack(box, chk, FALSE);
  pack(box, gtk_label_new("Callsign"), FALSE);
  e_call = entry(reporter_call[0] ? reporter_call : rade_callsign, sizeof(reporter_call) - 1, 10);
  pack(box, e_call, FALSE);
  pack(box, gtk_label_new("Locator"), FALSE);
  e_grid = entry(reporter_grid, 6, 7);
  pack(box, e_grid, FALSE);
  pack(box, gtk_label_new("Message"), FALSE);
  e_msg = entry(reporter_msg, 100, 20);
  pack(box, e_msg, TRUE);
  pack(box, button("Apply", G_CALLBACK(apply_cb)), FALSE);

  box = row_box(outer);
  pack(box, button("Tune to station", G_CALLBACK(tune_cb)), FALSE);
  pack(box, button("Request QSY", G_CALLBACK(qsy_cb)), FALSE);
  GtkWidget *acc = gtk_check_button_new_with_label("Accept QSY Request");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(acc), reporter_accept_qsy);
  g_signal_connect(acc, "toggled", G_CALLBACK(accept_cb), NULL);
  pack(box, acc, FALSE);
  lbl_status = gtk_label_new("");
  gtk_widget_set_name(lbl_status, "boldlabel");
  gtk_label_set_ellipsize(GTK_LABEL(lbl_status), PANGO_ELLIPSIZE_END);
  gtk_widget_set_halign(lbl_status, GTK_ALIGN_START);
  pack(box, lbl_status, TRUE);
  lbl_note = gtk_label_new(note);
  gtk_label_set_ellipsize(GTK_LABEL(lbl_note), PANGO_ELLIPSIZE_END);
  gtk_widget_set_halign(lbl_note, GTK_ALIGN_START);
  pack(outer, lbl_note, FALSE);

  // filters, all of them combine
  box = row_box(outer);
  pack(box, gtk_label_new("Filter"), FALSE);
  GtkWidget *combo = gtk_combo_box_text_new();

  for (int i = 0; i < NBANDS; i++) { gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), bands[i].name); }

  filter_combo(box, combo, &reporter_f_band, NBANDS);
  combo = gtk_combo_box_text_new();

  for (int i = 0; i < NDIST; i++) {
    char text[32] = "All distances";

    if (i > 0) { snprintf(text, sizeof(text), "up to %d km", distances[i]); }

    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), text);
  }

  filter_combo(box, combo, &reporter_f_dist, NDIST);
  combo = gtk_combo_box_text_new();

  for (int i = 0; i < 3; i++) { gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), modes[i]); }

  filter_combo(box, combo, &reporter_f_mode, 3);
  GtkWidget *recent = gtk_check_button_new_with_label("Last 15 min");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(recent), reporter_f_recent);
  g_signal_connect(recent, "toggled", G_CALLBACK(filter_cb), &reporter_f_recent);
  pack(box, recent, FALSE);
  lbl_count = gtk_label_new("");
  pack(box, lbl_count, FALSE);

  store = gtk_list_store_new(NCOL, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT, G_TYPE_INT,
                             G_TYPE_STRING, G_TYPE_DOUBLE, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
                             G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT, G_TYPE_STRING,
                             G_TYPE_INT64, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_BOOLEAN);
  rows = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)gtk_tree_iter_free);
  GtkTreeModel *filtered = gtk_tree_model_filter_new(GTK_TREE_MODEL(store), NULL);
  gtk_tree_model_filter_set_visible_column(GTK_TREE_MODEL_FILTER(filtered), C_SHOW);
  GtkTreeModel *sorted = gtk_tree_model_sort_new_with_model(filtered);
  view = gtk_tree_view_new_with_model(sorted);
  g_object_unref(store);
  g_object_unref(filtered);
  g_object_unref(sorted);
  add_column("Callsign", C_CALL, 0, 0);
  add_column("Locator", C_GRID, 0, 0);
  add_column("km", C_KM, 1, 0);
  add_column("Hdg", C_HDG, 1, 0);
  add_column("MHz", C_FREQ, 1, 0);
  add_column("Mode", C_MODE, 0, 0);
  add_column("Status", C_STATE, 0, 0);
  add_column("Message", C_MSG, 0, 180);
  add_column("Last TX", C_LASTTX, 0, 0);
  add_column("RX call", C_RXCALL, 0, 0);
  add_column("RX mode", C_RXMODE, 0, 0);
  add_column("SNR", C_SNR, 1, 0);
  add_column("Version", C_VERSION, 0, 140);
  add_column("Updated", C_UPDATE, 0, 0);
  g_signal_connect(view, "row-activated", G_CALLBACK(row_activated_cb), NULL);
  gtk_tree_sortable_set_sort_func(GTK_TREE_SORTABLE(sorted), C_FREQ, freq_sort, NULL, NULL);
  gtk_tree_sortable_set_sort_column_id(GTK_TREE_SORTABLE(sorted), C_FREQ, GTK_SORT_ASCENDING);
  GtkWidget *sw = gtk_scrolled_window_new(NULL, NULL);
  gtk_container_add(GTK_CONTAINER(sw), view);
  gtk_box_pack_start(GTK_BOX(outer), sw, TRUE, TRUE, 0);

  shown_generation = reporter_generation() - 1;
  gtk_widget_show_all(win);
}

void reporter_ui_start(void) {
  if (radio_is_remote || timer_id != 0) { return; }

  apply_config();
  timer_id = g_timeout_add(500, timer_cb, NULL);
}
