// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 DG5YHZ  (see LIZENZ_DG5YHZ.md)
/*
 * fdv_reporter_ui.h  --  FreeDV Reporter window and coupling to the radio
 */

#ifndef REPORTER_UI_H
#define REPORTER_UI_H

#include <gtk/gtk.h>

// saved in the props file (radio.c)
extern int  reporter_enabled;
extern char reporter_call[16];
extern char reporter_grid[12];
extern char reporter_msg[128];
extern char reporter_host[128];     // empty = qso.freedv.org
extern int  reporter_accept_qsy;    // follow incoming QSY requests
extern int  reporter_f_band;        // list filters, 0 = off
extern int  reporter_f_recent;
extern int  reporter_f_dist;
extern int  reporter_f_mode;

void reporter_ui_start(void);       // once, after the radio has been started
void reporter_ui_open(GtkWidget *parent);

#endif
