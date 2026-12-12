// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/* RADE (FreeDV) receive menu for piHPSDR
 *
 * Selects RADE off / V1 / V2 for the active receiver and shows the decoder status.
 * RADE only acts while the receiver is in DIGU or DIGL.
 *
 *   This program is free software: you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation, either version 3 of the License, or
 *   (at your option) any later version.
 */

#include <gtk/gtk.h>
#include <stdio.h>
#include <string.h>

#include "fdv_reporter_ui.h"
#include "mode.h"
#include "new_menu.h"
#include "radio.h"
#include "rade_menu.h"
#include "rade_rx.h"
#include "rade_tx.h"
#include "receiver.h"
#include "vfo.h"

static GtkWidget *dialog = NULL;
static GtkWidget *combo = NULL;
static GtkWidget *lbl_state = NULL;
static GtkWidget *lbl_sig = NULL;
static GtkWidget *lbl_buf = NULL;
static GtkWidget *lbl_err = NULL;
static RECEIVER *myrx;
static guint timer_id = 0;
static gulong combo_handler = 0;

static void cleanup(void) {
  if (timer_id != 0) {
    g_source_remove(timer_id);
    timer_id = 0;
  }

  if (dialog != NULL) {
    GtkWidget *tmp = dialog;
    dialog = NULL;
    gtk_widget_destroy(tmp);
    sub_menu = NULL;
    active_menu  = NO_MENU;
    radio_save_state();
  }
}

static gboolean close_cb(void) {
  cleanup();
  return TRUE;
}

static gboolean update_cb(gpointer data) {
  if (dialog == NULL) { return FALSE; }

  rade_rx_status_t st;
  rade_rx_get_status(&st);
  char text[160];
  int mode = vfo[myrx->id].mode;

  if (myrx->rade_mode == 0) {
    snprintf(text, sizeof(text), "RADE is off");
  } else if (mode != modeDIGU && mode != modeDIGL) {
    snprintf(text, sizeof(text), "RADE V%d selected - set the mode to DIGU or DIGL", myrx->rade_mode);
  } else if (!st.active) {
    snprintf(text, sizeof(text), "RADE V%d selected - decoder not running", myrx->rade_mode);
  } else {
    snprintf(text, sizeof(text), "RADE V%d active (%s)", st.version, mode == modeDIGU ? "DIGU" : "DIGL");
  }

  gtk_label_set_text(GTK_LABEL(lbl_state), text);

  if (st.active && st.sync) {
    int n = snprintf(text, sizeof(text), "SYNC   SNR %.1f dB   Offset %+.1f Hz", st.snr_db, st.freq_offset);

    if (st.version == 2 && st.clock_ppm != 0.0f) {
      snprintf(text + n, sizeof(text) - n, "   Clock %+.0f ppm", st.clock_ppm);
    }
  } else if (st.active && st.mistune > 0) {
    snprintf(text, sizeof(text), "no sync   signal too HIGH in frequency - tune UP (USB) / DOWN (LSB)");
  } else if (st.active && st.mistune < 0) {
    snprintf(text, sizeof(text), "no sync   signal too LOW in frequency - tune DOWN (USB) / UP (LSB)");
  } else if (st.active) {
    snprintf(text, sizeof(text), "no sync");
  } else {
    text[0] = 0;
  }

  gtk_label_set_text(GTK_LABEL(lbl_sig), text);

  if (st.active) {
    snprintf(text, sizeof(text), "Buffer %d ms   underruns %lu   dropped %lu", st.fill_ms, st.underruns, st.dropped);
  } else {
    text[0] = 0;
  }

  gtk_label_set_text(GTK_LABEL(lbl_buf), text);
  return TRUE;
}

static void call_cb(GtkWidget *widget, gpointer data) {
  snprintf(rade_callsign, sizeof(rade_callsign), "%s", gtk_entry_get_text(GTK_ENTRY(widget)));

  for (char *p = rade_callsign; *p; p++) { *p = g_ascii_toupper(*p); }
}

static void reporter_cb(GtkWidget *widget, gpointer data) {
  extern GtkWidget *top_window;
  cleanup();                       // close this menu, the window stays open
  reporter_ui_open(top_window);
}

static void rade_cb(GtkWidget *widget, gpointer data) {
  int val = gtk_combo_box_get_active(GTK_COMBO_BOX(widget));
  char err[160];

  if (rx_set_rade(myrx, val, err, sizeof(err)) != 0) {
    gtk_label_set_text(GTK_LABEL(lbl_err), err);
    g_signal_handler_block(combo, combo_handler);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    g_signal_handler_unblock(combo, combo_handler);
  } else {
    gtk_label_set_text(GTK_LABEL(lbl_err), "");
  }
}

void rade_menu(GtkWidget *parent) {
  char title[64];
  dialog = gtk_dialog_new();
  gtk_window_set_transient_for(GTK_WINDOW(dialog), GTK_WINDOW(parent));
  //
  // This guards against changing the active receiver while the menu is open
  //
  myrx = active_receiver;
  snprintf(title, sizeof(title), "piHPSDR - RADE / FreeDV (RX%d)", myrx->id + 1);
  GtkWidget *headerbar = gtk_header_bar_new();
  gtk_window_set_titlebar(GTK_WINDOW(dialog), headerbar);
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(headerbar), TRUE);
  gtk_header_bar_set_title(GTK_HEADER_BAR(headerbar), title);
  g_signal_connect (dialog, "delete_event", G_CALLBACK (close_cb), NULL);
  g_signal_connect (dialog, "destroy", G_CALLBACK (close_cb), NULL);
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_column_spacing (GTK_GRID(grid), 10);
  gtk_grid_set_row_spacing (GTK_GRID(grid), 5);
  GtkWidget *btn = gtk_button_new_with_label("Close");
  gtk_widget_set_name(btn, "close_button");
  g_signal_connect (btn, "button-press-event", G_CALLBACK(close_cb), NULL);
  gtk_grid_attach(GTK_GRID(grid), btn, 0, 0, 1, 1);
  GtkWidget *lbl;

  if (radio_is_remote) {
    lbl = gtk_label_new("RADE runs on the server and is not available on a client.");
    gtk_widget_set_name(lbl, "boldlabel");
    gtk_grid_attach(GTK_GRID(grid), lbl, 0, 1, 3, 1);
    gtk_container_add(GTK_CONTAINER(content), grid);
    sub_menu = dialog;
    gtk_widget_show_all(dialog);
    return;
  }

  lbl = gtk_label_new("RADE decoder");
  gtk_widget_set_name(lbl, "boldlabel");
  gtk_widget_set_halign(lbl, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), lbl, 0, 1, 1, 1);
  combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), NULL, "Off");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), NULL, "RADE V1");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), NULL, "RADE V2");
  gtk_combo_box_set_active(GTK_COMBO_BOX(combo), myrx->rade_mode);
  my_combo_attach(GTK_GRID(grid), combo, 1, 1, 1, 1);
  combo_handler = g_signal_connect(combo, "changed", G_CALLBACK(rade_cb), NULL);
  lbl_state = gtk_label_new("");
  gtk_widget_set_name(lbl_state, "boldlabel");
  gtk_widget_set_halign(lbl_state, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), lbl_state, 0, 2, 3, 1);
  lbl_sig = gtk_label_new("");
  gtk_widget_set_name(lbl_sig, "boldlabel");
  gtk_widget_set_halign(lbl_sig, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), lbl_sig, 0, 3, 3, 1);
  lbl_buf = gtk_label_new("");
  gtk_widget_set_halign(lbl_buf, GTK_ALIGN_START);
  gtk_grid_attach(GTK_GRID(grid), lbl_buf, 0, 4, 3, 1);
  lbl_err = gtk_label_new("");
  gtk_widget_set_halign(lbl_err, GTK_ALIGN_START);
  gtk_label_set_line_wrap(GTK_LABEL(lbl_err), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(lbl_err), 60);
  gtk_grid_attach(GTK_GRID(grid), lbl_err, 0, 5, 3, 1);
  lbl = gtk_label_new("RADE works in DIGU or DIGL. The receive filter must pass about 900 - 2100 Hz.");
  gtk_widget_set_halign(lbl, GTK_ALIGN_START);
  gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(lbl), 60);
  gtk_grid_attach(GTK_GRID(grid), lbl, 0, 6, 3, 1);
  lbl = gtk_label_new("TX callsign");
  gtk_widget_set_name(lbl, "boldlabel");
  gtk_widget_set_halign(lbl, GTK_ALIGN_END);
  gtk_grid_attach(GTK_GRID(grid), lbl, 0, 7, 1, 1);
  GtkWidget *call = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(call), RADE_CALL_SIZE - 1);
  gtk_entry_set_text(GTK_ENTRY(call), rade_callsign);
  g_signal_connect(call, "changed", G_CALLBACK(call_cb), NULL);
  gtk_grid_attach(GTK_GRID(grid), call, 1, 7, 1, 1);
  GtkWidget *rep = gtk_button_new_with_label("FreeDV Reporter");
  g_signal_connect(rep, "clicked", G_CALLBACK(reporter_cb), NULL);
  gtk_grid_attach(GTK_GRID(grid), rep, 2, 7, 1, 1);
  gtk_container_add(GTK_CONTAINER(content), grid);
  sub_menu = dialog;
  gtk_widget_show_all(dialog);
  update_cb(NULL);
  timer_id = g_timeout_add(250, update_cb, NULL);
}
